#include "analysis/memory.hpp"
#include "operands.hpp"
#include "taipan/support/diagnostic.hpp"

#include <algorithm>
#include <deque>

namespace taipan {
namespace {
// Only one acquisition can be active. Every incoming edge must agree on
// the exact site, owner and payload binding, including loop backedges.
struct Guard {
    ValueId site, owner;
    PlaceId binding;
    bool write;
    bool operator==(const Guard&) const = default;
};
using State = std::optional<Guard>;

void require(bool valid, Span span = {}) {
    if (!valid) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR lock lifetime", span);
}

bool interrupts(const TirValue& value) {
    if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind)) {
        switch (op->builtin) {
        case BuiltinId::SyncRead: case BuiltinId::SyncWrite:
        case BuiltinId::TaskYield: case BuiltinId::TaskWaitReadable: case BuiltinId::TaskWaitWritable:
        case BuiltinId::TaskReadByte: case BuiltinId::TaskWriteByte:
        case BuiltinId::TimeSleep: case BuiltinId::TimeSleepMs:
            return true;
        default: return false;
        }
    }
    return std::holds_alternative<TirTaskCreate>(value.kind) || std::holds_alternative<TirTaskJoin>(value.kind)
        || std::holds_alternative<TirExecutorCreate>(value.kind);
}

[[noreturn]] void escape(Span span) {
    throw DiagnosticError(DiagnosticKind::Semantic,
        "a protected resource cannot escape its with block or be stored in another binding", span);
}

// Protected handles are created by acquisition, replacement and binding
// reads. An acquisition or replacement must initialize its own binding.
// Pre-index reads so a use after unlock is caught even on a different edge.
struct Borrows {
    std::vector<std::optional<ValueId>> places, values;
    std::vector<bool> slice_roots;

    Borrows(const TypeStore& types, const TirFunction& f)
        : places(f.places.size()), values(f.values.size()), slice_roots(f.values.size()) {
        for (const auto& block : f.blocks) for (const auto& instruction : block.instructions) {
            const auto* init = std::get_if<TirAssign>(&instruction);
            if (!init) continue;
            const auto& source = f.values.at(init->value.value);
            const auto* op = std::get_if<TirBuiltinCall>(&source.kind);
            if (op && (op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite)
                    && types.is_storage(source.type)) {
                require(!places.at(init->place.value) && !values.at(init->value.value)
                    && !f.places.at(init->place.value).parameter, init->span);
                places[init->place.value] = values[init->value.value] = init->value;
            }
        }
        for (const auto& block : f.blocks) for (const auto& instruction : block.instructions) {
            const auto* assign = std::get_if<TirAssign>(&instruction);
            if (!assign) continue;
            const auto* op = std::get_if<TirBuiltinCall>(&f.values.at(assign->value.value).kind);
            if (op && op->builtin == BuiltinId::SyncReplace) {
                require(!values.at(assign->value.value) && places.at(assign->place.value).has_value(), assign->span);
                values[assign->value.value] = places[assign->place.value];
            }
        }
        for (std::size_t i = 0; i < f.values.size(); ++i)
            if (const auto* read = std::get_if<TirRead>(&f.values[i].kind))
                values[i] = places.at(read->place.value);
        for (const auto& value : f.values) {
            const auto* view = std::get_if<TirSlice>(&value.kind);
            if (!view || !values.at(view->object.value)) continue;
            // Rebinding may retire the place. A dedicated read must still
            // retain this particular backing allocation through unlock.
            const auto& root = f.values.at(view->object.value);
            require(types.is_vec(root.type) && std::holds_alternative<TirRead>(root.kind), value.span);
            slice_roots[view->object.value] = true;
        }
    }

    bool uses_payload(const TirValue& value, const State& held) const {
        bool used = false;
        analysis_detail::reads(value.kind, [&](ValueId id) {
            if (const auto site = values.at(id.value)) {
                if (!held || held->site != *site) escape(value.span);
                used = true;
            }
            return true;
        }, [&](PlaceId place) {
            if (const auto site = places.at(place.value))
                if (!held || held->site != *site || !std::holds_alternative<TirRead>(value.kind))
                    escape(value.span);
            return true;
        });
        return used;
    }
};

// Vec reads detach nested values, pop transfers an element, and insertion
// copies its argument. None of these operations exports the owner handle.
bool scoped_operation(BuiltinId op) {
    switch (op) {
    case BuiltinId::BufferRead: case BuiltinId::BufferWrite: case BuiltinId::BufferLength:
    case BuiltinId::VecRead: case BuiltinId::VecWrite: case BuiltinId::VecAppend:
    case BuiltinId::VecPop: case BuiltinId::VecLength: case BuiltinId::StringJoin:
    case BuiltinId::BoxGet: case BuiltinId::BoxSet: case BuiltinId::SyncUnlock:
    case BuiltinId::Sum: case BuiltinId::All: case BuiltinId::Any: case BuiltinId::Min:
    case BuiltinId::Max: case BuiltinId::BoolConvert: return true;
    default: return is_statistic(op);
    }
}

void check_function(const Tir& tir, const TirFunction& f, const std::vector<bool>& interrupted) {
    const auto cfg = analyze_control_flow(f);
    const Borrows borrowed(tir.types, f);
    std::vector<State> incoming(f.blocks.size());
    std::vector<bool> reached(f.blocks.size());
    std::deque<BlockId> queue{f.entry};
    reached.at(f.entry.value) = true;
    while (!queue.empty()) {
        const auto block = queue.front();
        queue.pop_front();
        const auto& source = f.blocks.at(block.value);
        auto held = incoming[block.value];
        std::size_t cleanup = 0;
        for (std::size_t i = 0; i <= source.instructions.size(); ++i) {
            while (cleanup < source.cleanups.size() && source.cleanups[cleanup].before_instruction == i) {
                const auto& point = source.cleanups[cleanup++];
                if (held) {
                    require(std::ranges::find(point.values, held->owner) == point.values.end());
                    if (borrowed.values[held->site.value]) {
                        for (auto value : point.values)
                            require(!borrowed.slice_roots.at(value.value));
                        if (std::ranges::find(point.values, held->site) != point.values.end()) {
                            // A writer can hand off the acquisition slot only
                            // to the immediately initialized, still-live place.
                            const auto* init = i ? std::get_if<TirAssign>(&source.instructions[i - 1]) : nullptr;
                            require(held->write && init && init->place == held->binding && init->value == held->site);
                        }
                        require(std::ranges::find(point.places, held->binding) == point.places.end());
                    }
                    require(point.tasks.empty() && point.executors.empty());
                }
            }
            if (i == source.instructions.size()) break;
            const auto& instruction = source.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                const auto binding = borrowed.places.at(assign->place.value);
                const auto origin = borrowed.values.at(assign->value.value);
                if (binding || origin) {
                    if (!held || binding != held->site || origin != held->site || assign->place != held->binding)
                        escape(assign->span);
                    const auto* previous = i ? std::get_if<ValueId>(&source.instructions[i - 1]) : nullptr;
                    const auto* op = std::get_if<TirBuiltinCall>(&f.values.at(assign->value.value).kind);
                    require(previous && *previous == assign->value && op &&
                        (assign->value == held->site || op->builtin == BuiltinId::SyncReplace), assign->span);
                }
                if (held && !held->write && assign->place == held->binding && assign->value != held->site)
                    throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", assign->span);
                continue;
            }
            if (const auto* store = std::get_if<TirStore>(&instruction)) {
                if (borrowed.values.at(store->pointer.value) || borrowed.values.at(store->value.value))
                    escape(store->span);
                continue;
            }
            const auto* id = std::get_if<ValueId>(&instruction);
            if (!id) continue;
            const auto& value = f.values.at(id->value);
            const auto* call = std::get_if<TirCall>(&value.kind);
            const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
            if (borrowed.uses_payload(value, held)) {
                bool mutates = false;
                if (call) {
                    const auto& callee = tir.functions.at(call->function.value);
                    if (callee.foreign || callee.mutates_receiver
                        || (callee.return_type != tir.types.void_type() && !tir.types.is_plain_data(callee.return_type)))
                        escape(value.span);
                    // The managed identity checker validates the callee's
                    // transitive writes per argument and field.
                } else if (const auto* slice = std::get_if<TirSlice>(&value.kind)) {
                    // The alias analysis follows sub-slices and helper returns
                    // and rejects any view still in use past this unlock.
                    require(tir.types.is_vec(f.values.at(slice->object.value).type), value.span);
                } else {
                    if (!op || !scoped_operation(op->builtin)) escape(value.span);
                    mutates = writes_storage(op->builtin) && borrowed.values.at(op->arguments.front().value);
                }
                if (!held->write && mutates)
                    throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", value.span);
            }
            if (held && (interrupts(value) || (call && interrupted.at(call->function.value))))
                throw DiagnosticError(DiagnosticKind::Semantic,
                    "cannot acquire another lock, suspend, start or join a Task while holding a lock", value.span);
            if (!op) continue;
            const auto& args = op->arguments;
            if (op->builtin == BuiltinId::SyncCreate) {
                require(args.size() == 1 && tir.types.is_lock(value.type)
                    && tir.types.get(value.type).parameters.front() == f.values.at(args.front().value).type, value.span);
            } else if (op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite) {
                require(args.size() == 1 && i + 1 < source.instructions.size(), value.span);
                const auto owner = f.values.at(args.front().value).type;
                const auto* init = std::get_if<TirAssign>(&source.instructions[i + 1]);
                const bool write = op->builtin == BuiltinId::SyncWrite;
                require(tir.types.is_lock(owner) && (write || tir.types.get(owner).kind == TypeKind::RwLock)
                    && tir.types.get(owner).parameters.front() == value.type && init && init->value == *id
                    && f.places.at(init->place.value).type == value.type, value.span);
                held = Guard{*id, args.front(), init->place, write};
            } else if (op->builtin == BuiltinId::SyncReplace) {
                require(held && args.size() == 2 && args.front() == held->owner
                    && borrowed.values.at(id->value) == held->site && tir.types.is_storage(value.type)
                    && f.places.at(held->binding.value).type == value.type
                    && f.values.at(args.back().value).type == value.type && i + 1 < source.instructions.size(), value.span);
                if (!held->write)
                    throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", value.span);
                const auto* assign = std::get_if<TirAssign>(&source.instructions[i + 1]);
                require(assign && assign->value == *id && assign->place == held->binding, value.span);
            } else if (op->builtin == BuiltinId::SyncUnlock) {
                require(held && !args.empty() && args.front() == held->owner
                    && value.type == tir.types.void_type(), value.span);
                const bool managed = borrowed.values.at(held->site.value).has_value();
                require(args.size() == (managed || held->write ? 2u : 1u), value.span);
                if (managed && !held->write) {
                    require(args.back() == held->site, value.span);
                } else if (held->write) {
                    const auto& final = f.values.at(args.back().value);
                    const auto* read = std::get_if<TirRead>(&final.kind);
                    require(read && read->place == held->binding && final.type == f.places.at(held->binding.value).type
                        && i && std::get_if<ValueId>(&source.instructions[i - 1])
                        && std::get<ValueId>(source.instructions[i - 1]) == args.back(), value.span);
                }
                held.reset();
            }
        }
        if (const auto* returned = std::get_if<TirReturn>(&source.terminator)) {
            require(!held);
            for (auto id : {returned->value, returned->receiver})
                if (id && borrowed.values.at(id->value)) escape(f.values.at(id->value).span);
        }
        for (auto next : cfg.successors.at(block.value)) {
            if (reached.at(next.value)) require(incoming[next.value] == held);
            else {
                reached[next.value] = true;
                incoming[next.value] = held;
                queue.push_back(next);
            }
        }
    }
}
}

void check_lock_lifetimes(const Tir& tir, Analysis* analysis, OwnershipReplay replay) {
    // Propagate through callees, including recursive functions, so a helper
    // cannot suspend a local Executor while its caller owns a pthread lock.
    std::vector<bool> interrupted(tir.functions.size());
    std::vector<std::vector<std::size_t>> callers(tir.functions.size());
    std::vector<std::size_t> pending;
    std::vector<const TirFunction*> synchronized;
    for (const auto& f : tir.functions) {
        if (f.foreign || replay.waiting(f.id.value)) continue;
        if (analysis && replay.find(f.id.value)) {
            if (analysis->functions[f.id.value].interrupts_lock) {
                interrupted[f.id.value] = true;
                pending.push_back(f.id.value);
            }
            continue;
        }
        bool uses_lock = false;
        for (const auto& value : f.values) {
            if (const auto* call = std::get_if<TirCall>(&value.kind))
                callers.at(call->function.value).push_back(f.id.value);
            if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind))
                uses_lock |= op->builtin == BuiltinId::SyncCreate || op->builtin == BuiltinId::SyncReplace || op->builtin == BuiltinId::SyncUnlock
                    || op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite;
            if (!interrupted[f.id.value] && interrupts(value)) {
                interrupted[f.id.value] = true;
                pending.push_back(f.id.value);
            }
        }
        if (analysis) analysis->functions[f.id.value].checks_lock = uses_lock;
        if (uses_lock) synchronized.push_back(&f);
    }
    while (!pending.empty()) {
        const auto current = pending.back();
        pending.pop_back();
        for (auto caller : callers[current]) if (!interrupted[caller]) {
            interrupted[caller] = true;
            pending.push_back(caller);
        }
    }
    if (analysis) for (std::size_t i = 0; i < interrupted.size(); ++i)
        analysis->functions[i].interrupts_lock = interrupted[i];
    for (const auto* f : synchronized) check_function(tir, *f, interrupted);
}
}
