#include "analysis/memory.hpp"
#include "execution_rules.hpp"
#include "task.hpp"
#include "taipan/support/diagnostic.hpp"

#include <algorithm>

namespace taipan {
namespace {
using Mask = std::uint8_t;
using State = std::vector<Mask>;
constexpr Mask inactive = 1, active = 2, either = 3;
enum class Op : unsigned { Start, Use, Finish, Quiet, Join };
// Explicit joins point to the call. Task cleanup points to the submission.
// Executor cleanup has no task site.
struct Event { std::size_t site; Op op; std::optional<ValueId> task{}; };
struct ExecutionFlow {
    TirControlFlow cfg;
    std::size_t count{};
    std::vector<std::vector<Event>> events;
};

std::optional<ExecutionFlow> project_execution(const Tir& tir, const TirFunction& f,
                                               const FunctionMemoryPlan& plan) {
    ExecutionFlow flow;
    if (f.foreign) return flow;
    std::vector<std::optional<std::size_t>> sites(f.values.size());
    std::vector<std::optional<ValueId>> bindings(f.places.size());
    std::vector<std::vector<std::size_t>> children;
    for (std::size_t i = 0; i < f.values.size(); ++i) {
        const auto& value = f.values[i];
        if (value.type.value >= tir.types.size()) return std::nullopt;
        if (const auto* join = std::get_if<TirTaskJoin>(&value.kind))
            if (!analysis_detail::valid_task_join(tir, f, value.type, *join)) return std::nullopt;
        const auto kind = tir.types.get(value.type).kind;
        if (std::holds_alternative<TirExecutorCreate>(value.kind)) {
            if (kind != TypeKind::Executor) return std::nullopt;
            sites[i] = flow.count++;
        } else if (std::holds_alternative<TirTaskCreate>(value.kind)) {
            if (kind != TypeKind::Task) return std::nullopt;
            sites[i] = flow.count++;
        } else if ((kind == TypeKind::Executor || kind == TypeKind::Task)
            && !std::holds_alternative<TirRead>(value.kind)) return std::nullopt;
    }
    if (!flow.count) return flow;
    try { flow.cfg = analyze_control_flow(f); }
    catch (const DiagnosticError&) { return std::nullopt; }
    if (plan.cleanups.size() != f.blocks.size()) return std::nullopt;
    children.resize(flow.count);
    // The Stage 0 handle model permits exactly one fresh local binding for
    // each Executor or named Task; no reassignment, alias or escaping handle.
    for (const auto& block : f.blocks) for (const auto& instruction : block.instructions)
        if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
            if (assign->place.value >= f.places.size() || assign->value.value >= f.values.size()) return std::nullopt;
            const auto type = f.places[assign->place.value].type;
            const auto kind = tir.types.get(type).kind;
            if (kind != TypeKind::Executor && kind != TypeKind::Task) continue;
            if (f.places[assign->place.value].parameter || bindings[assign->place.value]
                || f.values[assign->value.value].type != type || !sites[assign->value.value]) return std::nullopt;
            if (kind == TypeKind::Executor && !std::holds_alternative<TirExecutorCreate>(f.values[assign->value.value].kind)) return std::nullopt;
            if (kind == TypeKind::Task && !std::holds_alternative<TirTaskCreate>(f.values[assign->value.value].kind)) return std::nullopt;
            // Multiple bindings to the same creation site are outside this model.
            if (std::find(bindings.begin(), bindings.end(), assign->value) != bindings.end()) return std::nullopt;
            bindings[assign->place.value] = assign->value;
        }
    auto source_site = [&](ValueId id) -> std::optional<std::size_t> {
        if (id.value >= sites.size()) return {};
        if (sites[id.value]) return sites[id.value];
        if (const auto* read = std::get_if<TirRead>(&f.values[id.value].kind); read
            && read->place.value < bindings.size() && bindings[read->place.value])
            return sites[bindings[read->place.value]->value];
        return {};
    };
    std::vector<std::optional<std::size_t>> parents(f.values.size());
    for (std::size_t i = 0; i < f.values.size(); ++i) {
        if (const auto* task = std::get_if<TirTaskCreate>(&f.values[i].kind)) {
            if (!analysis_detail::valid_task_signature(tir, f, f.values[i].type, *task)) return std::nullopt;
            const auto parent = source_site(task->executor);
            if (!parent) return std::nullopt;
            parents[i] = *parent;
            children[*parent].push_back(*sites[i]);
        }
    }
    flow.events.resize(f.blocks.size());
    for (const auto& block : f.blocks) {
        auto& events = flow.events[block.id.value];
        const auto& cleanups = plan.cleanups[block.id.value];
        std::size_t next = 0;
        auto cleanup_at = [&](std::size_t position) {
            while (next < cleanups.size() && cleanups[next].before_instruction == position) {
                const auto& cleanup = cleanups[next++];
                for (auto id : cleanup.tasks) {
                    if (id.value >= sites.size() || !sites[id.value]
                        || !std::holds_alternative<TirTaskCreate>(f.values[id.value].kind)) return false;
                    events.push_back({*sites[id.value], Op::Finish, id});
                }
                for (auto id : cleanup.executors) {
                    if (id.value >= sites.size() || !sites[id.value]
                        || !std::holds_alternative<TirExecutorCreate>(f.values[id.value].kind)) return false;
                    for (auto child : children[*sites[id.value]]) events.push_back({child, Op::Quiet});
                    events.push_back({*sites[id.value], Op::Finish});
                }
            }
            return true;
        };
        for (std::size_t i = 0; i < block.instructions.size(); ++i) {
            if (!cleanup_at(i)) return std::nullopt;
            const auto& instruction = block.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (sites[assign->value.value]) events.push_back({*sites[assign->value.value], Op::Use});
            } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                if (id->value >= sites.size()) return std::nullopt;
                if (sites[id->value]) {
                    if (parents[id->value]) events.push_back({*parents[id->value], Op::Use});
                    events.push_back({*sites[id->value], Op::Start});
                } else if (const auto* join = std::get_if<TirTaskJoin>(&f.values[id->value].kind)) {
                    if (bindings[join->handle.value] != join->task) return std::nullopt;
                    events.push_back({*sites[join->task.value], Op::Join, *id});
                } else if (std::holds_alternative<TirRead>(f.values[id->value].kind)) {
                    const auto kind = tir.types.get(f.values[id->value].type).kind;
                    if (kind == TypeKind::Executor || kind == TypeKind::Task) {
                        const auto site = source_site(*id);
                        if (!site) return std::nullopt;
                        events.push_back({*site, Op::Use});
                    }
                }
            }
        }
        if (!cleanup_at(block.instructions.size()) || next != cleanups.size()) return std::nullopt;
        // Source lowering must close structured tasks/executors on every
        // return, including early returns; no outstanding handle may escape.
        if (std::holds_alternative<TirReturn>(block.terminator))
            for (std::size_t i = 0; i < flow.count; ++i) events.push_back({i, Op::Quiet});
    }
    return flow;
}

std::vector<State> infer(const ExecutionFlow& flow, const TirFunction& f, std::set<ValueId>& automatic_joins) {
    if (!flow.count) return {};
    std::vector<State> incoming(flow.events.size(), State(flow.count));
    auto outgoing = incoming;
    bool changed;
    do {
        changed = false;
        for (auto block : flow.cfg.order) {
            State state(flow.count, block == f.entry ? inactive : 0);
            for (auto predecessor : flow.cfg.predecessors[block.value])
                for (std::size_t i = 0; i < flow.count; ++i) state[i] |= outgoing[predecessor.value][i];
            if (!state.front()) continue; // No reachable predecessor fact yet.
            incoming[block.value] = state;
            for (const auto& [site, op, task] : flow.events[block.value]) {
                if (op == Op::Start) state[site] = active;
                else if (op == Op::Finish) {
                    // Masks only grow. A guarded cleanup can wait if even one
                    // incoming path still has an active task at this point.
                    if (task && (state[site] & active)) automatic_joins.insert(*task);
                    state[site] = inactive;
                }
                else if (op == Op::Join) {
                    // Predecessor masks only grow. Any path with a consumed
                    // handle invalidates this join, including a loop backedge.
                    state[site] = execution_rules::transitions[state[site]][static_cast<unsigned>(op)];
                    if (!state[site])
                        throw DiagnosticError(DiagnosticKind::Semantic, "Task.join() may only be called once on each execution path", f.values[task->value].span);
                }
            }
            changed |= state != outgoing[block.value];
            outgoing[block.value] = std::move(state);
        }
    } while (changed);
    return incoming;
}

bool check(const ExecutionFlow& flow, BlockId entry, const std::vector<State>& incoming) {
    if (!flow.count) return incoming.empty();
    if (incoming.size() != flow.events.size()) return false;
    for (const auto& state : incoming) {
        if (state.size() != flow.count) return false;
        for (auto mask : state) if (!mask || mask > either) return false;
    }
    for (auto mask : incoming[entry.value]) if (!execution_rules::included[inactive][mask]) return false;
    for (auto block : flow.cfg.order) {
        auto state = incoming[block.value];
        for (const auto& event : flow.events[block.value]) {
            auto& mask = state[event.site];
            mask = execution_rules::transitions[mask][static_cast<unsigned>(event.op)];
            if (!mask) return false;
        }
        for (auto successor : flow.cfg.successors[block.value])
            for (std::size_t i = 0; i < flow.count; ++i)
                if (!execution_rules::included[state[i]][incoming[successor.value][i]]) return false;
    }
    return true;
}
}

void infer_execution_lifetimes(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay) {
    plan.automatic_task_joins.clear();
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        auto& memory = plan.functions.at(i);
        const auto& f = tir.functions[i];
        if (auto* saved = replay.cached(i)) {
            memory.execution_in = std::move(saved->execution_in);
            memory.automatic_joins = std::move(saved->automatic_joins);
        } else {
            const auto flow = project_execution(tir, f, memory);
            if (!flow) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR execution lifetime schedule", {});
            memory.automatic_joins.clear();
            memory.execution_in = infer(*flow, f, memory.automatic_joins);
        }
        for (auto id : memory.automatic_joins) plan.automatic_task_joins.insert(f.values.at(id.value).span);
    }
}

bool verify_execution_lifetimes(const Tir& tir, const MemoryPlan& plan) {
    if (plan.functions.size() != tir.functions.size()) return false;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& memory = plan.functions[i];
        const auto flow = project_execution(tir, tir.functions[i], memory);
        if (!flow || !check(*flow, tir.functions[i].entry, memory.execution_in)) return false;
    }
    return true;
}
}
