#include "analysis/memory.hpp"
#include "availability.hpp"
#include "operands.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {
namespace {
using availability::Op;
using analysis_detail::reads;
using Facts = std::vector<bool>;
struct Event { std::size_t carrier; Op op; };
struct ResourceFlow {
    TirControlFlow cfg;
    Facts entry;
    std::vector<std::vector<Event>> events;
};

bool same_cleanup(const TirCleanup& a, const TirCleanup& b) {
    return a.before_instruction == b.before_instruction && a.values == b.values
        && a.places == b.places && a.tasks == b.tasks && a.executors == b.executors;
}

std::optional<ResourceFlow> project(const Tir& tir, const TirFunction& function,
                                    const FunctionMemoryPlan& memory) {
    ResourceFlow result;
    if (function.foreign) {
        if (!function.blocks.empty() || !memory.cleanups.empty()) return std::nullopt;
        return result;
    }
    try { result.cfg = analyze_control_flow(function); }
    catch (const DiagnosticError&) { return std::nullopt; }
    if (memory.cleanups.size() != function.blocks.size()) return std::nullopt;
    std::vector<std::optional<std::size_t>> places(function.places.size()), values(function.values.size());
    for (std::size_t i = 0; i < places.size(); ++i) {
        const auto& place = function.places[i];
        if (place.type.value >= tir.types.size()) return std::nullopt;
        if (place.parameter && (*place.parameter >= function.parameters.size()
            || function.parameters[*place.parameter] != place.type)) return std::nullopt;
        if (!tir.types.is_resource(place.type)) continue;
        places[i] = result.entry.size();
        result.entry.push_back(place.parameter.has_value());
    }
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto type = function.values[i].type;
        if (type.value >= tir.types.size()) return std::nullopt;
        if (!tir.types.is_resource(type)) continue;
        values[i] = result.entry.size();
        result.entry.push_back(false);
    }
    result.events.resize(function.blocks.size());
    for (const auto& block : function.blocks) {
        auto& events = result.events[block.id.value];
        const auto& cleanups = memory.cleanups[block.id.value];
        if (cleanups.size() != block.cleanups.size()) return std::nullopt;
        auto emit = [&](const auto& slots, auto id, Op op) {
            if (id.value >= slots.size()) return false;
            if (auto index = slots[id.value]) events.push_back({*index, op});
            return true;
        };
        auto use = [&](ValueId id) { return emit(values, id, Op::Read); };
        auto read = [&](PlaceId id) { return emit(places, id, Op::Read); };
        std::size_t cleanup_index = 0;
        auto cleanup_at = [&](std::size_t pos) {
            while (cleanup_index < cleanups.size() && cleanups[cleanup_index].before_instruction == pos) {
                const auto& cleanup = cleanups[cleanup_index];
                if (!same_cleanup(cleanup, block.cleanups[cleanup_index++])) return false;
                for (const auto id : cleanup.values)
                    if (id.value >= values.size() || !values[id.value] || !emit(values, id, Op::Drop)) return false;
                for (const auto id : cleanup.places)
                    if (id.value >= places.size() || !places[id.value] || function.places[id.value].parameter
                        || !emit(places, id, Op::Drop)) return false;
                for (const auto id : cleanup.tasks)
                    if (id.value >= values.size() || !std::holds_alternative<TirTaskCreate>(function.values[id.value].kind)) return false;
                for (const auto id : cleanup.executors)
                    if (id.value >= values.size() || !std::holds_alternative<TirExecutorCreate>(function.values[id.value].kind)) return false;
            }
            return true;
        };
        for (std::size_t i = 0; i < block.instructions.size(); ++i) {
            if (!cleanup_at(i)) return std::nullopt;
            if (result.entry.empty()) continue;
            const auto& instruction = block.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (!use(assign->value) || !emit(places, assign->place, Op::Write)) return std::nullopt;
            } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                if (!use(store->pointer) || !use(store->value)) return std::nullopt;
            } else {
                const auto id = std::get<ValueId>(instruction);
                if (id.value >= values.size() || !reads(function.values[id.value].kind, use, read)
                    || !emit(values, id, Op::Write)) return std::nullopt;
            }
        }
        if (const auto* ret = std::get_if<TirReturn>(&block.terminator)) {
            if (ret->value && !use(*ret->value)) return std::nullopt;
            if (ret->receiver && !use(*ret->receiver)) return std::nullopt;
        }
        if (!cleanup_at(block.instructions.size()) || cleanup_index != cleanups.size()) return std::nullopt;
        if (const auto* branch = std::get_if<TirBranch>(&block.terminator))
            if (!use(branch->condition)) return std::nullopt;
    }
    return result;
}

// Must-dataflow starts at top, except the true function entry. Reads do not
// generate facts. The independent checker below validates all uses and edges.
std::vector<Facts> infer(const ResourceFlow& flow, BlockId entry) {
    if (flow.entry.empty()) return {};
    std::vector<Facts> incoming(flow.events.size(), Facts(flow.entry.size(), true));
    auto outgoing = incoming;
    bool changed;
    do {
        changed = false;
        for (auto block : flow.cfg.order) {
            auto facts = flow.entry;
            if (block != entry) {
                facts.assign(flow.entry.size(), true);
                for (auto predecessor : flow.cfg.predecessors[block.value])
                    for (std::size_t i = 0; i < facts.size(); ++i)
                        facts[i] = facts[i] && outgoing[predecessor.value][i];
            }
            incoming[block.value] = facts;
            for (const auto [carrier, op] : flow.events[block.value])
                if (op != Op::Read) facts[carrier] = *availability::advance(facts[carrier], op);
            changed |= facts != outgoing[block.value];
            outgoing[block.value] = std::move(facts);
        }
    } while (changed);
    return incoming;
}

bool verify(const ResourceFlow& flow, BlockId entry, const std::vector<Facts>& incoming) {
    if (flow.entry.empty()) return incoming.empty();
    if (incoming.size() != flow.events.size()) return false;
    for (const auto& facts : incoming)
        if (facts.size() != flow.entry.size()) return false;
    for (std::size_t i = 0; i < flow.entry.size(); ++i)
        if (!availability::implies(incoming[entry.value][i], flow.entry[i])) return false;
    for (const auto block : flow.cfg.order) {
        auto facts = incoming[block.value];
        for (const auto [carrier, op] : flow.events[block.value]) {
            const auto next = availability::advance(facts[carrier], op);
            if (!next.has_value()) return false;
            facts[carrier] = *next;
        }
        for (auto successor : flow.cfg.successors[block.value])
            for (std::size_t i = 0; i < facts.size(); ++i)
                if (!availability::implies(incoming[successor.value][i], facts[i])) return false;
    }
    return true;
}
}

bool check_value_definitions(const TirFunction& function, const FunctionMemoryPlan& memory) {
    const auto& incoming = memory.defined_in;
    if (function.foreign) {
        if (!incoming.empty() || !function.blocks.empty()) return false;
        return true;
    }
    TirControlFlow cfg;
    try { cfg = analyze_control_flow(function); }
    catch (const DiagnosticError&) { return false; }
    const auto count = function.values.size();
    if (incoming.size() != function.blocks.size()) return false;
    for (const auto& facts : incoming) if (facts.size() != count) return false;
    for (bool fact : incoming[function.entry.value]) if (fact) return false;
    std::vector<bool> defined_once(count);
    for (const auto& block : function.blocks) {
        auto facts = incoming[block.id.value];
        auto use = [&](ValueId id) {
            return id.value < count && availability::advance(facts[id.value], Op::Read).has_value();
        };
        auto read = [&](PlaceId id) { return id.value < function.places.size(); };
        for (const auto& instruction : block.instructions) {
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (!read(assign->place) || !use(assign->value)) return false;
            } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                if (!use(store->pointer) || !use(store->value)) return false;
            } else {
                const auto id = std::get<ValueId>(instruction);
                if (id.value >= count || defined_once[id.value]
                    || !reads(function.values[id.value].kind, use, read)) return false;
                defined_once[id.value] = true;
                facts[id.value] = *availability::advance(facts[id.value], Op::Write);
            }
        }
        if (const auto* ret = std::get_if<TirReturn>(&block.terminator)) {
            if ((ret->value && !use(*ret->value)) || (ret->receiver && !use(*ret->receiver))) return false;
        } else if (const auto* branch = std::get_if<TirBranch>(&block.terminator)) {
            if (!use(branch->condition)) return false;
        }
        for (auto successor : cfg.successors[block.id.value])
            for (std::size_t j = 0; j < count; ++j)
                if (!availability::implies(incoming[successor.value][j], facts[j])) return false;
    }
    return true;
}

bool verify_value_definitions(const Tir& tir, const MemoryPlan& plan) {
    if (plan.functions.size() != tir.functions.size()) return false;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        if (!check_value_definitions(tir.functions[i], plan.functions[i])) return false;
    }
    return true;
}

void infer_resource_carriers(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay) {
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        auto& memory = plan.functions.at(i);
        if (auto* saved = replay.cached(i)) {
            memory.resource_live_in = std::move(saved->resource_live_in);
            continue;
        }
        const auto flow = project(tir, tir.functions[i], memory);
        if (!flow) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR resource carrier schedule", {});
        memory.resource_live_in = infer(*flow, tir.functions[i].entry);
    }
}

bool verify_resource_carriers(const Tir& tir, const MemoryPlan& plan) {
    if (plan.functions.size() != tir.functions.size()) return false;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& memory = plan.functions[i];
        const auto flow = project(tir, tir.functions[i], memory);
        if (!flow || !verify(*flow, tir.functions[i].entry, memory.resource_live_in)) return false;
    }
    return true;
}
}
