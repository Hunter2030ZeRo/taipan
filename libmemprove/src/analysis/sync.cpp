#include "analysis/memory.hpp"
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

void check_function(const Tir& tir, const TirFunction& f, const std::vector<bool>& interrupted) {
    const auto cfg = analyze_control_flow(f);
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
                    require(point.tasks.empty() && point.executors.empty());
                }
            }
            if (i == source.instructions.size()) break;
            const auto& instruction = source.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (held && !held->write && assign->place == held->binding && assign->value != held->site)
                    throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", assign->span);
                continue;
            }
            const auto* id = std::get_if<ValueId>(&instruction);
            if (!id) continue;
            const auto& value = f.values.at(id->value);
            const auto* call = std::get_if<TirCall>(&value.kind);
            if (held && (interrupts(value) || (call && interrupted.at(call->function.value))))
                throw DiagnosticError(DiagnosticKind::Semantic,
                    "cannot acquire another lock, suspend, start or join a Task while holding a lock", value.span);
            const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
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
            } else if (op->builtin == BuiltinId::SyncUnlock) {
                require(held && args.size() == (held->write ? 2u : 1u) && args.front() == held->owner
                    && value.type == tir.types.void_type(), value.span);
                if (held->write) {
                    const auto& final = f.values.at(args.back().value);
                    const auto* read = std::get_if<TirRead>(&final.kind);
                    require(read && read->place == held->binding && final.type == f.places.at(held->binding.value).type
                        && i && std::get_if<ValueId>(&source.instructions[i - 1])
                        && std::get<ValueId>(source.instructions[i - 1]) == args.back(), value.span);
                }
                held.reset();
            }
        }
        if (std::holds_alternative<TirReturn>(source.terminator)) require(!held);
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

void check_lock_lifetimes(const Tir& tir) {
    // Propagate through callees, including recursive functions, so a helper
    // cannot suspend a local Executor while its caller owns a pthread lock.
    std::vector<bool> interrupted(tir.functions.size());
    std::vector<std::vector<std::size_t>> callers(tir.functions.size());
    std::vector<std::size_t> pending;
    std::vector<const TirFunction*> synchronized;
    for (const auto& f : tir.functions) {
        if (f.foreign) continue;
        bool uses_lock = false;
        for (const auto& value : f.values) {
            if (const auto* call = std::get_if<TirCall>(&value.kind))
                callers.at(call->function.value).push_back(f.id.value);
            if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind))
                uses_lock |= op->builtin == BuiltinId::SyncCreate || op->builtin == BuiltinId::SyncUnlock
                    || op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite;
            if (!interrupted[f.id.value] && interrupts(value)) {
                interrupted[f.id.value] = true;
                pending.push_back(f.id.value);
            }
        }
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
    for (const auto* f : synchronized) check_function(tir, *f, interrupted);
}
}
