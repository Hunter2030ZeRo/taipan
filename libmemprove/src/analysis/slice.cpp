#include "analysis/memory.hpp"
#include "taipan/support/diagnostic.hpp"
#include <set>

namespace taipan {
namespace {
using Origins = std::set<std::size_t>;
using State = std::vector<Origins>;
bool merge(Origins& target, const Origins& source) {
    const auto before = target.size();
    target.insert(source.begin(), source.end());
    return before != target.size();
}
struct Live {
    std::vector<bool> places, values;
    bool operator==(const Live&) const = default;
};
std::vector<ValueId> operands(const TirValue& value) {
    if (const auto* join = std::get_if<TirTaskJoin>(&value.kind)) return {join->task};
    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
        auto result = task->arguments; result.push_back(task->executor); return result;
    }
    if (const auto* executor = std::get_if<TirExecutorCreate>(&value.kind))
        return executor->workers ? std::vector<ValueId>{*executor->workers} : std::vector<ValueId>{};
    if (const auto* slice = std::get_if<TirSlice>(&value.kind)) return {slice->object};
    if (const auto* index = std::get_if<TirSliceIndex>(&value.kind)) return {index->object};
    if (const auto* call = std::get_if<TirCall>(&value.kind)) return call->arguments;
    if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) return call->arguments;
    return {};
}
}

void analyze_slices(const Tir& tir, Analysis& analysis, OwnershipReplay replay) {
    auto slice = [&](TypeId type) { return tir.types.get(type).kind == TypeKind::Slice; };
    std::vector<Origins> summaries(tir.functions.size());
    for (std::size_t i = 0; i < summaries.size(); ++i) if (replay.find(i)) {
        const auto& parameters = analysis.functions[i].slice_return_parameters;
        summaries[i].insert(parameters.begin(), parameters.end());
    }
    auto analyze = [&](const TirFunction& function, bool validate) {
        bool present = slice(function.return_type);
        for (const auto& value : function.values) present |= slice(value.type);
        for (const auto& place : function.places) present |= slice(place.type);
        if (!present) return Origins{};
        const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
        const auto local_origins = vc + function.parameters.size();
        const auto& backings = analysis.functions[function.id.value].array_backings;
        const auto flow = analyze_control_flow(function);
        State entry(pc);
        for (std::size_t i = 0; i < pc; ++i)
            if (slice(function.places[i].type) && function.places[i].parameter)
                entry[i].insert(local_origins + *function.places[i].parameter);
        std::vector<State> incoming(bc, State(pc)), outgoing(bc, State(pc));
        std::vector<Origins> values(vc);
        bool changed;
        auto transfer = [&](BlockId block, State state) {
            for (const auto& instruction : function.blocks[block.value].instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    if (slice(function.places[assign->place.value].type)) state[assign->place.value] = values[assign->value.value];
                } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    const auto& value = function.values[id->value];
                    if (!slice(value.type)) continue;
                    Origins origin;
                    if (const auto* read = std::get_if<TirRead>(&value.kind)) origin = state[read->place.value];
                    else if (const auto* view = std::get_if<TirSlice>(&value.kind)) {
                        if (slice(function.values[view->object.value].type)) origin = values[view->object.value];
                        else origin.insert(backings.at(view->object.value).value_or(id->value));
                    } else if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                        for (const auto parameter : summaries[call->function.value])
                            merge(origin, values.at(call->arguments.at(parameter).value));
                    } else throw DiagnosticError(DiagnosticKind::Internal, "invalid borrowed Slice producer", value.span);
                    changed |= merge(values[id->value], origin);
                }
            }
            return state;
        };
        do {
            changed = false;
            for (const auto block : flow.order) {
                auto state = block == function.entry ? entry : State(pc);
                if (block != function.entry) for (const auto predecessor : flow.predecessors[block.value])
                    for (std::size_t i = 0; i < pc; ++i) merge(state[i], outgoing[predecessor.value][i]);
                incoming[block.value] = state;
                state = transfer(block, std::move(state));
                changed |= state != outgoing[block.value];
                outgoing[block.value] = std::move(state);
            }
        } while (changed);
        Origins returned;
        if (slice(function.return_type)) for (const auto block : flow.order)
            if (const auto* result = std::get_if<TirReturn>(&function.blocks[block.value].terminator); result && result->value)
                for (const auto origin : values[result->value->value]) {
                    if (origin < local_origins) {
                        if (validate) throw DiagnosticError(DiagnosticKind::Semantic,
                            "cannot return a Slice borrowing a function-local array value or Vec; return owned storage or borrow a Slice parameter", function.values[result->value->value].span);
                    } else returned.insert(origin - local_origins);
                }
        if (!validate) return returned;

        // Isolated backing slots are reused on loop iterations. A previous view must be
        // dead before another execution of its construction overwrites that slot.
        const Live dead{std::vector<bool>(pc), std::vector<bool>(vc)};
        std::vector<Live> live_in(bc, dead), live_out(bc, dead);
        std::vector<std::vector<Live>> after(bc);
        auto backwards = [&](BlockId block, Live live, bool record) {
            const auto& source = function.blocks[block.value];
            if (const auto* result = std::get_if<TirReturn>(&source.terminator); result && result->value && slice(function.return_type))
                live.values[result->value->value] = true;
            if (record) after[block.value].resize(source.instructions.size());
            for (std::size_t i = source.instructions.size(); i-- > 0;) {
                if (record) after[block.value][i] = live;
                const auto& instruction = source.instructions[i];
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    if (slice(function.places[assign->place.value].type)) {
                        const bool needed = live.places[assign->place.value];
                        live.places[assign->place.value] = false;
                        if (needed) live.values[assign->value.value] = true;
                    }
                } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    const bool needed = live.values[id->value];
                    live.values[id->value] = false;
                    const auto& value = function.values[id->value];
                    if (const auto* read = std::get_if<TirRead>(&value.kind); read && slice(value.type) && needed) live.places[read->place.value] = true;
                    for (const auto operand : operands(value)) if (slice(function.values[operand.value].type)) live.values[operand.value] = true;
                }
            }
            return live;
        };
        do {
            changed = false;
            for (auto it = flow.order.rbegin(); it != flow.order.rend(); ++it) {
                auto live = dead;
                for (const auto successor : flow.successors[it->value]) {
                    for (std::size_t j = 0; j < pc; ++j) live.places[j] = live.places[j] || live_in[successor.value].places[j];
                    for (std::size_t j = 0; j < vc; ++j) live.values[j] = live.values[j] || live_in[successor.value].values[j];
                }
                live_out[it->value] = live;
                live = backwards(*it, std::move(live), false);
                changed |= live != live_in[it->value];
                live_in[it->value] = std::move(live);
            }
        } while (changed);
        for (const auto block : flow.order) {
            (void)backwards(block, live_out[block.value], true);
            auto state = incoming[block.value];
            const auto& instructions = function.blocks[block.value].instructions;
            for (std::size_t i = 0; i < instructions.size(); ++i) {
                if (const auto* assign = std::get_if<TirAssign>(&instructions[i])) {
                    if (slice(function.places[assign->place.value].type)) state[assign->place.value] = values[assign->value.value];
                } else if (const auto* id = std::get_if<ValueId>(&instructions[i])) {
                    const auto& value = function.values[id->value];
                    const auto* view = std::get_if<TirSlice>(&value.kind);
                    if (!view || slice(function.values[view->object.value].type)) continue;
                    if (backings.at(view->object.value)) continue;
                    const auto& live = after[block.value][i];
                    auto conflict = [&] { throw DiagnosticError(DiagnosticKind::Semantic,
                        "Slice backing would be overwritten by a later loop iteration while an earlier view is still live", value.span); };
                    for (std::size_t j = 0; j < pc; ++j) if (live.places[j] && state[j].contains(id->value)) conflict();
                    for (std::size_t j = 0; j < vc; ++j) if (j != id->value && live.values[j] && values[j].contains(id->value)) conflict();
                }
            }
        }
        return returned;
    };
    bool changed;
    do {
        changed = false;
        for (const auto& function : tir.functions) if (!function.foreign && replay.active(function.id.value))
            changed |= merge(summaries[function.id.value], analyze(function, false));
    } while (changed);
    for (const auto& function : tir.functions) if (!function.foreign && replay.active(function.id.value)) {
        const auto parameters = analyze(function, true);
        analysis.functions[function.id.value].slice_return_parameters.assign(parameters.begin(), parameters.end());
    }
}
}
