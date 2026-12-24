#include "analysis/memory.hpp"
#include "buffer_lifetime_rules.hpp"
#include "operands.hpp"
#include "task.hpp"
#include "taipan/support/diagnostic.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <numeric>

namespace taipan {
namespace {
using Plan = BufferLifetimePlan;
using State = Plan::State;
using States = std::set<State>;
using Path = managed::Path;
using Index = std::size_t;
using Indices = std::vector<Index>;
constexpr Index max_leaves = 128, max_states = 128, max_total_states = 4096;
constexpr Index absent = static_cast<Index>(-1);

struct Leaf {
    Path path;
    TypeId type;
    Index cell = absent; // Immutable strings always use the existing guard.
};
using Slot = std::vector<Leaf>;

bool flatten(const TypeStore& types, TypeId id, Path& path, Slot& leaves) {
    if (!types.is_resource(id)) return true;
    const auto& type = types.get(id);
    if (types.is_storage(id) || type.resource || id == types.string()) {
        if (type.resource && !type.releaser) return false;
        leaves.push_back({path, id});
        return leaves.size() <= max_leaves;
    }
    if (type.kind != TypeKind::Struct) return false;
    for (std::uint32_t i = 0; i < type.parameters.size(); ++i) {
        path.push_back(i);
        if (!flatten(types, type.parameters[i], path, leaves)) return false;
        path.pop_back();
    }
    return true;
}

// Sources and destinations follow the same depth-first field order as LLVM.
// A call replaces the result and then the changed receiver as a single outcome.
enum class Kind { Use, Acquire, Copy, Capture, Transfer, Call, Return, Drop };
struct Event {
    Kind kind;
    Indices targets{};
    Indices sources{};
    Index callee = absent;
};
struct Flow {
    TirControlFlow cfg;
    BlockId entry;
    std::vector<Slot> slots;
    std::vector<TypeId> cells;
    State initial;
    std::vector<managed::Location> inputs;
    std::vector<managed::Output> outputs;
    std::vector<TypeId> output_types;
    std::set<Index> dependencies;
    std::vector<std::vector<Event>> events;

    void append(Indices& indices, Index slot) const {
        if (slot != absent)
            for (const auto& leaf : slots.at(slot))
                if (leaf.cell != absent) indices.push_back(leaf.cell);
    }
};

std::optional<Flow> project(const Tir& tir, const TirFunction& f, const FunctionMemoryPlan& plan) {
    if (f.foreign || plan.cleanups.size() != f.blocks.size()) return {};
    // Heap edges require the checked transfer plan and guarded drops.
    for (const auto& value : f.values)
        if (tir.types.owns_children(value.type) || tir.types.restricted_vector(value.type)
            || (std::holds_alternative<TirSliceIndex>(value.kind) && tir.types.has_native(value.type))) return {};
    const auto& types = tir.types;
    Flow flow;
    flow.entry = f.entry;
    Path path;
    // The first cells pin the caller's original inputs, even after reassignment.
    // Symbolic inputs can be distinct here: none can be released by this frame.
    // The caller substitutes actual, possibly equal, identities on return.
    for (Index i = 0; i < f.parameters.size(); ++i) {
        Slot fields;
        if (!flatten(types, f.parameters[i], path, fields)) return {};
        for (const auto& field : fields) if (field.type != types.string()) {
            flow.inputs.push_back({i, field.path});
            flow.cells.push_back(field.type);
        }
        if (flow.inputs.size() > max_leaves) return {};
    }
    auto outputs = [&](TypeId type, bool receiver) {
        Slot fields;
        if (!flatten(types, type, path, fields)) return false;
        for (const auto& field : fields) if (field.type != types.string()) {
            flow.outputs.push_back({receiver, field.path});
            flow.output_types.push_back(field.type);
        }
        return true;
    };
    if (!outputs(f.return_type, false) || (f.mutates_receiver &&
        (f.parameters.empty() || !outputs(f.parameters.front(), true)))) return {};
    flow.initial.resize(flow.inputs.size());
    std::iota(flow.initial.begin(), flow.initial.end(), 1);
    Indices places(f.places.size(), absent), values(f.values.size(), absent);
    Index total = 0;
    auto add_slot = [&](TypeId type, Index& slot, std::optional<Index> parameter = {}) {
        if (!types.is_resource(type)) return true;
        Slot fields;
        if (!flatten(types, type, path, fields) || (total += fields.size()) > max_leaves) return false;
        for (auto& field : fields) if (field.type != types.string()) {
            field.cell = flow.cells.size();
            flow.cells.push_back(field.type);
            std::uint16_t initial = 0;
            if (parameter) {
                const auto it = std::find(flow.inputs.begin(), flow.inputs.end(), managed::Location{*parameter, field.path});
                if (it == flow.inputs.end() || flow.cells[it - flow.inputs.begin()] != field.type) return false;
                initial = static_cast<std::uint16_t>(it - flow.inputs.begin() + 1);
            }
            flow.initial.push_back(initial);
        }
        slot = flow.slots.size();
        flow.slots.push_back(std::move(fields));
        return true;
    };
    for (Index i = 0; i < places.size(); ++i)
        if (!add_slot(f.places[i].type, places[i], f.places[i].parameter)) return {};
    for (Index i = 0; i < values.size(); ++i)
        if (!add_slot(f.values[i].type, values[i])) return {};
    // LLVM appends the managed fields of each Task frame after places and
    // values. Each argument is a separate slot, including repeated inputs.
    // The execution certificate separately covers the Task and Executor
    // handles, which are not managed payloads.
    std::map<Index, Indices> captures;
    for (Index i = 0; i < values.size(); ++i) {
        const auto* task = std::get_if<TirTaskCreate>(&f.values[i].kind);
        if (!task) continue;
        if (!analysis_detail::valid_task_signature(tir, f, f.values[i].type, *task)) return {};
        auto& frame = captures[i];
        for (auto argument : task->arguments) {
            Index slot = absent;
            if (!add_slot(f.values.at(argument.value).type, slot)) return {};
            if (slot != absent) frame.push_back(slot);
        }
    }
    if (flow.cells.size() == flow.inputs.size() || f.blocks.size() > max_total_states) return {};
    flow.cfg = analyze_control_flow(f);
    flow.events.resize(f.blocks.size());
    auto source = [&](Index slot, const Path& key, TypeId type) {
        if (slot != absent) for (const auto& field : flow.slots[slot])
            if (field.path == key && field.type == type) return field.cell;
        return absent;
    };
    auto value_slot = [&](ValueId id) { return values.at(id.value); };
    auto value_type = [&](ValueId id) { return f.values.at(id.value).type; };
    for (const auto& block : f.blocks) {
        auto& events = flow.events.at(block.id.value);
        const auto& cleanups = plan.cleanups.at(block.id.value);
        Index next = 0;
        auto join = [&](ValueId id) {
            const auto frame = captures.find(id.value);
            if (frame == captures.end()) return false;
            for (auto slot : frame->second) events.push_back({Kind::Drop, {slot}});
            return true;
        };
        auto cleanup = [&](Index position) {
            while (next < cleanups.size() && cleanups[next].before_instruction == position) {
                const auto& point = cleanups[next++];
                // Execution cleanup joins tasks before releasing temporaries
                // and bindings. A prior explicit join leaves inactive slots.
                for (auto id : point.tasks) if (!join(id)) return false;
                for (auto id : point.values) {
                    if (value_slot(id) == absent) return false;
                    events.push_back({Kind::Drop, {value_slot(id)}});
                }
                for (auto id : point.places) {
                    if (places.at(id.value) == absent) return false;
                    events.push_back({Kind::Drop, {places[id.value]}});
                }
            }
            return true;
        };
        for (Index i = 0; i < block.instructions.size(); ++i) {
            if (!cleanup(i)) return {};
            const auto& instruction = block.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                const auto target = places.at(assign->place.value);
                if (f.places[assign->place.value].type != value_type(assign->value)) return {};
                if (target != absent) {
                    Event copy{Kind::Copy, {target}};
                    flow.append(copy.sources, value_slot(assign->value));
                    events.push_back(std::move(copy));
                }
                continue;
            }
            const auto* id = std::get_if<ValueId>(&instruction);
            if (!id) return {}; // Indirect stores have no field-wise transfer model.
            const auto& value = f.values.at(id->value);
            const auto target = value_slot(*id);
            const auto& kind = value.kind;
            if (std::holds_alternative<TirAddress>(kind) || std::holds_alternative<TirLoad>(kind)
                || std::holds_alternative<TirReceiver>(kind)) return {};
            Event use{Kind::Use};
            analysis_detail::reads(kind, [&](ValueId v) { flow.append(use.sources, value_slot(v)); return true; },
                [&](PlaceId p) { flow.append(use.sources, places.at(p.value)); return true; });
            if (std::holds_alternative<TirTaskCreate>(kind)) {
                const auto& frame = captures.at(id->value);
                if (!frame.empty()) events.push_back({Kind::Capture, frame, std::move(use.sources)});
                continue;
            }
            if (const auto* finish = std::get_if<TirTaskJoin>(&kind)) {
                if (!analysis_detail::valid_task_join(tir, f, value.type, *finish) || !join(finish->task)) return {};
                continue;
            }
            if (const auto* call = std::get_if<TirCall>(&kind)) {
                const auto& callee = tir.functions.at(call->function.value);
                if (callee.return_type != value.type || callee.parameters.size() != call->arguments.size()) return {};
                for (Index j = 0; j < call->arguments.size(); ++j)
                    if (callee.parameters[j] != value_type(call->arguments[j])) return {};
                Event invocation{Kind::Call, {}, std::move(use.sources), call->function.value};
                if (target != absent) invocation.targets.push_back(target);
                if (callee.mutates_receiver) {
                    // Both results are produced at the call. The TIR receiver must
                    // immediately follow it, without an intervening discard.
                    ++i;
                    if (i >= block.instructions.size() || (next < cleanups.size() && cleanups[next].before_instruction == i)) return {};
                    const auto* receiver = std::get_if<ValueId>(&block.instructions[i]);
                    if (!receiver || callee.parameters.empty() || value_type(*receiver) != callee.parameters.front()) return {};
                    const auto* result = std::get_if<TirReceiver>(&f.values[receiver->value].kind);
                    if (!result || result->call != *id) return {};
                    if (value_slot(*receiver) != absent) invocation.targets.push_back(value_slot(*receiver));
                }
                Indices results;
                for (auto slot : invocation.targets) flow.append(results, slot);
                if (!invocation.sources.empty() || !results.empty()) {
                    if (callee.foreign) return {};
                    flow.dependencies.insert(invocation.callee);
                    events.push_back(std::move(invocation));
                } else for (auto slot : invocation.targets) events.push_back({Kind::Copy, {slot}});
                continue;
            }
            if (!use.sources.empty()) events.push_back(std::move(use));
            // Ownership enters the lock at construction. On unlock the
            // borrower relinquishes its carriers without releasing storage.
            // A Transfer targets individual cells, including struct fields.
            if (plan.managed_identity) {
                const auto& transfers = plan.managed_identity->lock_transfers;
                if (const auto move = transfers.find(id->value); move != transfers.end()) {
                    const auto* op = std::get_if<TirBuiltinCall>(&kind);
                    if (!op || op->arguments.empty()) return {};
                    const auto arg = op->arguments.back();
                    Event transfer{Kind::Transfer};
                    flow.append(transfer.sources, value_slot(arg));
                    for (const auto& ref : move->second) {
                        const auto slot = (ref.value ? values : places).at(ref.index);
                        const auto cell = source(slot, ref.path, value_type(arg));
                        if (cell == absent) return {};
                        transfer.targets.push_back(cell);
                    }
                    events.push_back(std::move(transfer));
                }
            }
            if (target == absent) continue;
            const auto* construct = std::get_if<TirConstruct>(&kind);
            const auto* builtin = std::get_if<TirBuiltinCall>(&kind);
            if ((builtin && builtin->builtin == BuiltinId::BufferCreate && value.type == types.buffer())
                || (builtin && builtin->builtin == BuiltinId::CollectionCreate && types.is_collection(value.type))
                || (builtin && builtin->builtin == BuiltinId::FsReadBytes)
                || (builtin && builtin->builtin == BuiltinId::BoxCreate && types.is_box(value.type))
                || (builtin && builtin->builtin == BuiltinId::SyncCreate && types.is_lock(value.type))
                // An incoming payload is isolated by the checked move. The
                // final version returns to the lock. Old versions follow RAII
                // through any outstanding guard-local slice backing slots.
                || (builtin && (builtin->builtin == BuiltinId::SyncRead || builtin->builtin == BuiltinId::SyncWrite
                                || builtin->builtin == BuiltinId::SyncReplace)
                    && types.is_storage(value.type))
                || acquires_vector_result(types, value)
                || (construct && types.get(value.type).resource)) {
                events.push_back({Kind::Acquire, {target}});
                continue;
            }
            Event copy{Kind::Copy, {target}};
            for (const auto& field : flow.slots[target]) {
                if (field.cell == absent) continue;
                auto key = field.path;
                Index from = absent;
                if (const auto* read = std::get_if<TirRead>(&kind)) {
                    from = places.at(read->place.value);
                } else if (const auto* select = std::get_if<TirField>(&kind)) {
                    from = value_slot(select->object);
                    key.insert(key.begin(), select->index);
                } else if (const auto* update = std::get_if<TirUpdateField>(&kind)) {
                    from = value_slot(update->object);
                    if (!key.empty() && key.front() == update->index) {
                        key.erase(key.begin());
                        from = value_slot(update->value);
                    }
                } else if (construct && !key.empty()) {
                    const auto it = std::find(construct->fields.begin(), construct->fields.end(), key.front());
                    if (it == construct->fields.end()) return {};
                    from = value_slot(construct->arguments.at(it - construct->fields.begin()));
                    key.erase(key.begin());
                } else return {};
                const auto cell = source(from, key, field.type);
                if (cell == absent) return {};
                copy.sources.push_back(cell);
            }
            events.push_back(std::move(copy));
        }
        const auto* returned = std::get_if<TirReturn>(&block.terminator);
        if (returned) {
            Event output{Kind::Return};
            if (returned->value) {
                if (value_type(*returned->value) != f.return_type) return {};
                flow.append(output.sources, value_slot(*returned->value));
            }
            if (returned->receiver.has_value() != f.mutates_receiver) return {};
            if (returned->receiver) {
                if (value_type(*returned->receiver) != f.parameters.front()) return {};
                flow.append(output.sources, value_slot(*returned->receiver));
            }
            if (output.sources.size() != flow.outputs.size()) return {};
            events.push_back(std::move(output));
        }
        if (!cleanup(block.instructions.size()) || next != cleanups.size()) return {};
        if (returned)
            for (Index j = flow.slots.size(); j > 0; --j) events.push_back({Kind::Drop, {j - 1}});
    }
    return flow;
}

// IDs only distinguish simultaneously live allocations. Normalizing at each
// step lets different executions of a loop site introduce fresh identities.
void canonicalize(State& state) {
    // Pins, current fields and the two output channels bound temporary IDs.
    std::array<std::uint16_t, 4 * max_leaves + 1> names{};
    for (Index i = 0; i < state.size(); ++i) {
        auto& label = state[i];
        if (!label) continue;
        auto& name = names.at(label);
        if (!name) name = static_cast<std::uint16_t>(i + 1);
        label = name;
    }
}

bool canonical(const State& state, const std::vector<TypeId>& types, Index pins) {
    if (state.size() != types.size()) return false;
    for (Index i = 0; i < state.size(); ++i) {
        const Index label = state[i];
        if (i < pins && label != i + 1) return false;
        if (label && (label > i + 1 || state[label - 1] != label || types[i] != types[label - 1])) return false;
    }
    return true;
}

using Summaries = std::vector<States>;
using Actions = std::vector<BufferDrop>;

// Check all signatures before substituting any rows, including recursive
// calls. A new group is named by its first output column, never a later one.
bool valid_summary(const Flow& flow, const Plan& plan) {
    if (plan.inputs != flow.inputs || plan.outputs != flow.outputs ||
        plan.returns.empty() || plan.returns.size() > max_states) return false;
    for (const auto& row : plan.returns) {
        if (row.size() != flow.outputs.size()) return false;
        for (Index i = 0; i < row.size(); ++i) {
            if (!row[i]) return false;
            const Index root = row[i] - 1;
            if (root < flow.inputs.size()) {
                if (flow.output_types[i] != flow.cells[root]) return false;
            } else {
                const auto first = root - flow.inputs.size();
                if (first > i || row[first] != row[i] || flow.output_types[first] != flow.output_types[i]) return false;
            }
        }
    }
    return true;
}

// A whole-slot replacement retains all its new fields. Earlier old fields
// are already discarded; later ones still retain their aliases. This matches
// the order in which the backend tests and releases sibling fields.
bool replace(const Flow& flow, State& state, const Event& event, const State& replacement,
             Actions* actions, bool first) {
    Index cursor = 0, action = 0;
    for (auto index : event.targets) {
        const auto& slot = flow.slots[index];
        for (Index j = 0; j < slot.size(); ++j) {
            const auto cell = slot[j].cell;
            auto decision = BufferRelease::Guarded;
            if (cell != absent) {
                const auto old = state[cell];
                // Submission writes a fresh or already joined frame. LLVM
                // stores into it directly, with no implicit discard.
                if (event.kind == Kind::Capture && old) return false;
                std::uint16_t next = 0;
                if (event.kind != Kind::Drop) {
                    if (cursor >= replacement.size()) return false;
                    next = replacement[cursor++];
                }
                state[cell] = next;
                if (actions) {
                    const bool others = old && std::find(state.begin(), state.end(), old) != state.end();
                    const bool retained = old && std::find(replacement.begin(), replacement.end(), old) != replacement.end();
                    const auto free = buffer_lifetime_rules::release[2 * unsigned(old != 0) + unsigned(others)][retained];
                    decision = free ? BufferRelease::Direct : BufferRelease::Skip;
                }
            }
            if (actions) {
                if (first) actions->push_back({index, decision, j});
                else if (actions->at(action).action != decision) actions->at(action).action = BufferRelease::Guarded;
                ++action;
            }
        }
    }
    return cursor == replacement.size();
}

// Replay every joint call outcome, including aliases between a result and
// the changed receiver. A borrowed label is substituted with the caller's
// actual argument cell. A fresh group gets one new ID per dynamic call.
bool replay(const Flow& flow, BlockId block, States states, const Summaries& summaries,
            States& exits, States& returns, Actions* drops) {
    for (const auto& event : flow.events[block.value]) {
        if (states.empty()) return drops == nullptr;
        States next;
        Actions actions;
        bool first = true;
        for (const auto& entry : states) {
            State sources;
            for (auto index : event.sources) {
                if (!entry.at(index)) return false;
                sources.push_back(entry[index]);
            }
            if (event.kind == Kind::Use) continue;
            if (event.kind == Kind::Transfer) {
                if (sources.size() != 1) return false;
                auto result = entry;
                for (const auto cell : event.targets)
                    if (result.at(cell) == sources.front()) result[cell] = 0;
                // No input pin, Task frame or unaccounted sibling may remain.
                if (std::ranges::find(result, sources.front()) != result.end()) return false;
                canonicalize(result);
                next.insert(std::move(result));
                continue;
            }
            if (event.kind == Kind::Return) {
                // Snapshot both outputs before the first terminal cleanup.
                State row(entry.begin(), entry.begin() + flow.inputs.size());
                row.insert(row.end(), sources.begin(), sources.end());
                canonicalize(row);
                returns.emplace(row.begin() + flow.inputs.size(), row.end());
                if (returns.size() > max_states) return false;
                auto retained = entry;
                retained.insert(retained.end(), sources.begin(), sources.end());
                next.insert(std::move(retained));
                continue;
            }
            auto apply = [&](const State& replacement) {
                auto result = entry;
                auto* releases = drops && event.kind != Kind::Capture ? &actions : nullptr;
                if (!replace(flow, result, event, replacement, releases, first)) return false;
                first = false;
                canonicalize(result);
                next.insert(std::move(result));
                return next.size() <= max_states;
            };
            if (event.kind == Kind::Call) {
                for (const auto& row : summaries.at(event.callee)) {
                    State replacement;
                    for (auto label : row) {
                        if (!label || label > sources.size() + row.size()) return false;
                        replacement.push_back(label <= sources.size() ? sources[label - 1]
                            : static_cast<std::uint16_t>(entry.size() + label - sources.size()));
                    }
                    if (!apply(replacement)) return false;
                }
            } else if (event.kind == Kind::Acquire) {
                if (!apply({static_cast<std::uint16_t>(entry.size() + 1)})) return false;
            } else if (!apply(sources)) return false;
        }
        if (event.kind != Kind::Use) states = std::move(next);
        if (drops) drops->insert(drops->end(), actions.begin(), actions.end());
    }
    if (drops && states.empty()) return false;
    if (flow.cfg.successors[block.value].empty()) {
        for (const auto& state : states)
            if (state.size() != flow.cells.size() + flow.outputs.size() ||
                std::any_of(state.begin() + flow.inputs.size(), state.begin() + flow.cells.size(),
                    [](auto label) { return label != 0; })) return false;
    }
    exits = std::move(states);
    return true;
}

// During recursive inference an empty summary means no returning path has
// been discovered yet. Such a path never contributes an optimistic fresh ID.
std::optional<Plan> infer(const Flow& flow, const Summaries& summaries) {
    std::vector<States> incoming(flow.events.size());
    incoming[flow.entry.value].insert(flow.initial);
    std::deque<std::pair<BlockId, State>> pending;
    pending.emplace_back(flow.entry, flow.initial);
    Index total = 1;
    Plan plan;
    plan.slots = flow.slots.size();
    plan.inputs = flow.inputs;
    plan.outputs = flow.outputs;
    while (!pending.empty()) {
        auto [block, state] = std::move(pending.front());
        pending.pop_front();
        States exits;
        if (!replay(flow, block, {state}, summaries, exits, plan.returns, nullptr)) return {};
        for (auto successor : flow.cfg.successors[block.value]) {
            auto& facts = incoming[successor.value];
            for (const auto& result : exits) if (facts.insert(result).second) {
                if (++total > max_total_states || facts.size() > max_states) return {};
                pending.emplace_back(successor, result);
            }
        }
    }
    plan.incoming.resize(incoming.size());
    plan.drops.resize(incoming.size());
    for (Index i = 0; i < incoming.size(); ++i)
        plan.incoming[i].assign(incoming[i].begin(), incoming[i].end());
    return plan;
}

// Check the supplied inductive invariant independently of worklist order.
// The checked rows at all normal returns must be exactly the supplied joint
// summary. Edges must cover every exit, even when recursive calls are involved.
bool check(const Flow& flow, const Plan& plan, const Summaries& summaries, std::vector<Actions>* populate = nullptr) {
    if (plan.slots != flow.slots.size() || plan.incoming.size() != flow.events.size()
        || plan.drops.size() != flow.events.size()) return false;
    std::vector<States> sets(flow.events.size());
    Index total = 0;
    for (Index i = 0; i < sets.size(); ++i) {
        if (plan.incoming[i].empty() || plan.incoming[i].size() > max_states
            || (total += plan.incoming[i].size()) > max_total_states) return false;
        for (const auto& state : plan.incoming[i])
            if (!canonical(state, flow.cells, flow.inputs.size()) || !sets[i].insert(state).second) return false;
    }
    if (sets[flow.entry.value] != States{flow.initial}) return false;
    States returns;
    for (auto block : flow.cfg.order) {
        States exits;
        Actions expected;
        if (!replay(flow, block, sets[block.value], summaries, exits, returns, &expected)) return false;
        if (populate) (*populate)[block.value] = std::move(expected);
        else if (expected != plan.drops[block.value]) return false;
        for (auto successor : flow.cfg.successors[block.value])
            if (!std::includes(sets[successor.value].begin(), sets[successor.value].end(), exits.begin(), exits.end())) return false;
    }
    return returns == plan.returns;
}
}

void infer_buffer_lifetimes(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay) {
    const auto count = tir.functions.size();
    std::vector<std::optional<Flow>> flows(count);
    std::vector<Indices> callers(count);
    Summaries summaries(count);
    std::deque<Index> pending;
    std::vector<bool> queued(count);
    for (Index i = 0; i < count; ++i) {
        auto& memory = plan.functions.at(i);
        if (replay.waiting(i)) continue;
        if (auto* saved = replay.find(i)) {
            memory.buffer_lifetime = std::move(saved->buffer_lifetime);
            if (memory.buffer_lifetime) summaries[i] = memory.buffer_lifetime->returns;
            continue;
        }
        memory.buffer_lifetime.reset();
        flows[i] = project(tir, tir.functions[i], memory);
        if (!flows[i]) continue;
        for (auto callee : flows[i]->dependencies) callers.at(callee).push_back(i);
        pending.push_back(i);
        queued[i] = true;
    }
    // A callee which exceeds the budget invalidates all dependent callers.
    // Independent functions can still use their own checked schedules.
    auto invalidate = [&](Index root) {
        Indices affected{root};
        while (!affected.empty()) {
            const auto i = affected.back();
            affected.pop_back();
            if (!flows[i]) continue;
            flows[i].reset();
            plan.functions[i].buffer_lifetime.reset();
            affected.insert(affected.end(), callers[i].begin(), callers[i].end());
        }
    };
    while (!pending.empty()) {
        const auto i = pending.front();
        pending.pop_front();
        queued[i] = false;
        if (!flows[i]) continue;
        const auto& flow = *flows[i];
        if (std::any_of(flow.dependencies.begin(), flow.dependencies.end(), [&](Index j) {
                return replay.find(j) ? !plan.functions[j].buffer_lifetime : !flows[j];
            })) {
            invalidate(i);
            continue;
        }
        auto& physical = plan.functions[i].buffer_lifetime;
        physical = infer(flow, summaries);
        if (!physical) { invalidate(i); continue; }
        if (physical->returns == summaries[i]) continue;
        summaries[i] = physical->returns;
        for (auto caller : callers[i]) if (flows[caller] && !queued[caller]) {
            pending.push_back(caller);
            queued[caller] = true;
        }
    }
    for (Index i = 0; i < count; ++i) {
        auto& physical = plan.functions[i].buffer_lifetime;
        if (!replay.find(i) && physical && (!valid_summary(*flows[i], *physical) ||
                         !check(*flows[i], *physical, summaries, &physical->drops))) invalidate(i);
    }
}

bool check_buffer_lifetimes(const Tir& tir, const MemoryPlan& plan, OwnershipReplay replay) {
    if (plan.functions.size() != tir.functions.size()) return false;
    try {
        Summaries summaries(plan.functions.size());
        std::vector<std::optional<Flow>> flows(plan.functions.size());
        for (Index i = 0; i < plan.functions.size(); ++i)
            if (const auto& physical = plan.functions[i].buffer_lifetime) {
                if (replay.cached(i)) {
                    summaries[i] = physical->returns;
                    continue;
                }
                flows[i] = project(tir, tir.functions[i], plan.functions[i]);
                if (!flows[i] || !valid_summary(*flows[i], *physical)) return false;
                summaries[i] = physical->returns;
            }
        for (Index i = 0; i < plan.functions.size(); ++i) {
            const auto& memory = plan.functions[i];
            if (!memory.buffer_lifetime || replay.cached(i)) continue;
            for (auto dependency : flows[i]->dependencies)
                if (!plan.functions.at(dependency).buffer_lifetime) return false;
            if (!check(*flows[i], *memory.buffer_lifetime, summaries)) return false;
        }
        return true;
    } catch (const DiagnosticError&) { return false; }
    catch (const std::out_of_range&) { return false; }
}

bool verify_buffer_lifetimes(const Tir& tir, const MemoryPlan& plan) {
    return check_buffer_lifetimes(tir, plan, {});
}
}
