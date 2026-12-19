#include "analysis/memory.hpp"
#include "buffer_bounds_rules.hpp"

#include <algorithm>
#include <bit>
#include <deque>
#include <stdexcept>

namespace taipan {
namespace {
using Plan = BufferBoundsPlan;
using Interval = Plan::Interval;
using State = Plan::State;
constexpr std::size_t max_cells = 262144;

bool access(const TirBuiltinCall& call) {
    return call.builtin == BuiltinId::BufferRead || call.builtin == BuiltinId::BufferWrite;
}

// Signed addition and subtraction trap on overflow. Clamp the endpoints
// without overflowing the checker, covering all normally returning results.
std::int64_t add(std::int64_t a, std::int64_t b) {
    if (b > 0 && a > INT64_MAX - b) return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b) return INT64_MIN;
    return a + b;
}

std::int64_t subtract(std::int64_t a, std::int64_t b) {
    if (b > 0 && a < INT64_MIN + b) return INT64_MIN;
    if (b < 0 && a > INT64_MAX + b) return INT64_MAX;
    return a - b;
}

Interval compare(BinaryOp op, Interval a, Interval b) {
    if (op == BinaryOp::Greater || op == BinaryOp::GreaterEqual) std::swap(a, b);
    if (op == BinaryOp::Less || op == BinaryOp::Greater) return {a.hi < b.lo, a.lo < b.hi};
    if (op == BinaryOp::LessEqual || op == BinaryOp::GreaterEqual) return {a.hi <= b.lo, a.lo <= b.hi};
    return {0, 1};
}

struct Bounds {
    const TypeStore& types;
    const TirFunction& f;
    std::vector<bool> addressed;
    std::vector<std::size_t> definitions;

    Bounds(const TypeStore& types, const TirFunction& f)
        : types(types), f(f), addressed(f.places.size()), definitions(f.values.size(), f.blocks.size()) {
        for (const auto& v : f.values)
            if (const auto* a = std::get_if<TirAddress>(&v.kind)) addressed.at(a->place.value) = true;
        for (const auto& block : f.blocks)
            for (const auto& instruction : block.instructions)
                if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    auto& owner = definitions.at(id->value);
                    if (owner != f.blocks.size()) throw std::invalid_argument("duplicate Buffer bounds definition");
                    owner = block.id.value;
                }
    }

    std::size_t slot(ValueId id) const { return f.places.size() + id.value; }
    TypeId type(ValueId id) const { return f.values.at(id.value).type; }

    Interval evaluate(const State& state, const TirValue& value) const {
        const auto get = [&](ValueId id) { return state.at(slot(id)); };
        const auto t = value.type;
        if (const auto* literal = std::get_if<TirInteger>(&value.kind)) {
            if (t == types.i64() || t == types.u32()) {
                const auto n = t == types.i64() ? std::bit_cast<std::int64_t>(literal->value)
                                                : static_cast<std::uint32_t>(literal->value);
                return {n, n};
            }
        }
        if (const auto* literal = std::get_if<TirBool>(&value.kind)) return {literal->value, literal->value};
        if (const auto* read = std::get_if<TirRead>(&value.kind)) {
            const auto place = read->place.value;
            // A raw store or a foreign call can change an address-taken
            // binding between any two reads. Never reuse its inferred value.
            if (!addressed.at(place) && f.places.at(place).type == t) {
                auto result = state.at(place);
                if (t == types.u32()) {
                    result.lo = std::max<std::int64_t>(0, result.lo);
                    result.hi = std::min<std::int64_t>(UINT32_MAX, result.hi);
                }
                return result;
            }
        }
        if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
            if (call->builtin == BuiltinId::BufferCreate || call->builtin == BuiltinId::BufferLength)
                return get(call->arguments.at(0));
            if (call->builtin == BuiltinId::BufferRead) return {0, 255};
        }
        if (const auto* neg = std::get_if<TirNegate>(&value.kind); neg && t == types.i64()) {
            const auto n = get(neg->operand);
            return {subtract(0, n.hi), subtract(0, n.lo)};
        }
        if (const auto* op = std::get_if<TirBinary>(&value.kind)) {
            const auto lhs = type(op->lhs);
            const auto a = get(op->lhs), b = get(op->rhs);
            if (lhs == type(op->rhs) && (lhs == types.i64() || lhs == types.u32()) && t == types.boolean())
                return compare(op->op, a, b);
            if (t == types.i64() && lhs == t && type(op->rhs) == t) {
                if (op->op == BinaryOp::Add) return {add(a.lo, b.lo), add(a.hi, b.hi)};
                if (op->op == BinaryOp::Subtract) return {subtract(a.lo, b.hi), subtract(a.hi, b.lo)};
            }
        }
        if (t == types.boolean()) return {0, 1};
        if (t == types.u32()) return {0, UINT32_MAX};
        return {};
    }

    bool proven(const State& state, const TirBuiltinCall& call) const {
        const auto& args = call.arguments;
        const bool write = call.builtin == BuiltinId::BufferWrite;
        if (args.size() != (write ? 3u : 2u) || type(args[0]) != types.buffer()
            || type(args[1]) != types.i64() || (write && type(args[2]) != types.u32())) return false;
        const auto length = state.at(slot(args[0]));
        const auto index = state.at(slot(args[1]));
        const auto byte = write ? state.at(slot(args[2])) : Interval{};
        return buffer_bounds_rules::direct[index.lo >= 0][index.hi < length.lo][write][byte.lo >= 0 && byte.hi <= 255];
    }

    // Refine a comparison only when it was evaluated here. The input TIR
    // value is a snapshot. Its binding may already have been reassigned.
    void refine_binding(State& state, const TirBlock& block, ValueId id) const {
        const auto* read = std::get_if<TirRead>(&f.values.at(id.value).kind);
        if (!read || definitions.at(id.value) != block.id.value || addressed.at(read->place.value)) return;
        for (auto it = block.instructions.rbegin(); it != block.instructions.rend(); ++it) {
            if (const auto* a = std::get_if<TirAssign>(&*it); a && a->place == read->place) return;
            if (const auto* v = std::get_if<ValueId>(&*it); v && *v == id) {
                state.at(read->place.value) = state.at(slot(id));
                return;
            }
        }
    }

    bool assume(State& state, const TirBlock& block, ValueId condition, bool truth) const {
        const auto test = state.at(slot(condition));
        if (truth < test.lo || truth > test.hi) return false;
        const auto* op = std::get_if<TirBinary>(&f.values.at(condition.value).kind);
        if (!op || definitions.at(condition.value) != block.id.value) return true;
        auto left = op->lhs, right = op->rhs;
        if (type(left) != type(right) || (type(left) != types.i64() && type(left) != types.u32())) return true;
        if (op->op != BinaryOp::Less && op->op != BinaryOp::LessEqual
            && op->op != BinaryOp::Greater && op->op != BinaryOp::GreaterEqual) return true;
        // Express the selected edge as left < right or left <= right.
        if ((op->op == BinaryOp::Greater || op->op == BinaryOp::GreaterEqual) == truth) std::swap(left, right);
        const bool strict = (op->op == BinaryOp::Less || op->op == BinaryOp::Greater) == truth;
        if (left == right) return !strict;
        auto& a = state.at(slot(left));
        auto& b = state.at(slot(right));
        if (strict ? a.lo >= b.hi : a.lo > b.hi) return false;
        a.hi = std::min(a.hi, b.hi - strict);
        b.lo = std::max(b.lo, a.lo + strict);
        refine_binding(state, block, left);
        refine_binding(state, block, right);
        return true;
    }

    template<class Edge>
    void visit(const TirBlock& block, State state, Edge edge, std::set<std::uint32_t>* direct = nullptr) const {
        for (const auto& instruction : block.instructions) {
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                const auto place = assign->place.value;
                state.at(place) = addressed.at(place) ? Interval{} : state.at(slot(assign->value));
            } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                const auto& value = f.values.at(id->value);
                if (direct) {
                    const auto* call = std::get_if<TirBuiltinCall>(&value.kind);
                    if (call && access(*call) && proven(state, *call)) direct->insert(id->value);
                }
                state.at(slot(*id)) = evaluate(state, value);
            }
        }
        if (const auto* jump = std::get_if<TirJump>(&block.terminator)) edge(jump->target, state);
        if (const auto* branch = std::get_if<TirBranch>(&block.terminator)) {
            auto yes = state;
            if (assume(yes, block, branch->condition, true)) edge(branch->yes, yes);
            if (assume(state, block, branch->condition, false)) edge(branch->no, state);
        }
    }
};

bool fits(const TirFunction& f) {
    const auto width = f.places.size() + f.values.size();
    return !f.foreign && width && f.blocks.size() <= max_cells / width;
}

bool merge(State& target, const State& source, bool widen) {
    if (target.empty()) {
        target = source;
        return true;
    }
    bool changed = false;
    for (std::size_t i = 0; i < target.size(); ++i) {
        auto& cell = target[i];
        const auto before = cell;
        if (source[i].lo < cell.lo) cell.lo = widen ? INT64_MIN : source[i].lo;
        if (source[i].hi > cell.hi) cell.hi = widen ? INT64_MAX : source[i].hi;
        changed |= cell != before;
    }
    return changed;
}

std::optional<Plan> infer(const TypeStore& types, const TirFunction& f) {
    if (!fits(f) || std::none_of(f.values.begin(), f.values.end(), [](const auto& value) {
        const auto* call = std::get_if<TirBuiltinCall>(&value.kind);
        return call && access(*call);
    })) return {};
    const Bounds bounds(types, f);
    Plan plan;
    plan.incoming.resize(f.blocks.size());
    plan.incoming.at(f.entry.value).resize(f.places.size() + f.values.size());
    std::deque<BlockId> pending{f.entry};
    std::vector<bool> queued(f.blocks.size());
    std::size_t budget = f.blocks.size() * 32;
    while (!pending.empty()) {
        if (!budget--) return {}; // Conservatively retain all runtime checks.
        const auto id = pending.front();
        pending.pop_front();
        queued[id.value] = false;
        bounds.visit(f.blocks.at(id.value), plan.incoming[id.value], [&](BlockId next, const State& state) {
            // Every cycle crosses a non-increasing block ID. Widen expanding
            // endpoints there, retaining the stable endpoint of a counter.
            if (merge(plan.incoming.at(next.value), state, next.value <= id.value) && !queued[next.value]) {
                queued[next.value] = true;
                pending.push_back(next);
            }
        });
    }
    // Never retain provisional decisions from an early loop iteration.
    for (const auto& block : f.blocks) {
        const auto& state = plan.incoming.at(block.id.value);
        if (!state.empty()) bounds.visit(block, state, [](BlockId, const State&) {}, &plan.direct);
    }
    return plan;
}

// Replay the inductive invariant, independently of the worklist/widening
// strategy. Every feasible edge must be covered, including loop backedges.
bool verify(const TypeStore& types, const TirFunction& f, const Plan& plan) {
    if (!fits(f) || plan.incoming.size() != f.blocks.size()) return false;
    const auto width = f.places.size() + f.values.size();
    if (plan.incoming.at(f.entry.value) != State(width)) return false;
    for (std::size_t i = 0; i < f.blocks.size(); ++i)
        if (f.blocks[i].id.value != i) return false;
    for (const auto& row : plan.incoming) {
        if (!row.empty() && row.size() != width) return false;
        for (const auto& interval : row) if (interval.lo > interval.hi) return false;
    }
    const Bounds bounds(types, f);
    std::set<std::uint32_t> direct;
    for (const auto& block : f.blocks) {
        const auto& in = plan.incoming.at(block.id.value);
        if (in.empty()) continue;
        bool covered = true;
        bounds.visit(block, in, [&](BlockId next, const State& out) {
            const auto& row = plan.incoming.at(next.value);
            if (row.empty()) { covered = false; return; }
            for (std::size_t i = 0; i < width; ++i)
                if (out[i].lo < row[i].lo || out[i].hi > row[i].hi) { covered = false; break; }
        }, &direct);
        if (!covered) return false;
    }
    return direct == plan.direct;
}
} // namespace

void infer_buffer_bounds(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay) {
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        auto* saved = replay.cached(i);
        plan.functions.at(i).buffer_bounds = saved ? std::move(saved->buffer_bounds) : infer(tir.types, tir.functions[i]);
    }
}

bool verify_buffer_bounds(const Tir& tir, const MemoryPlan& plan) {
    if (tir.functions.size() != plan.functions.size()) return false;
    try {
        for (std::size_t i = 0; i < tir.functions.size(); ++i) {
            const auto& cert = plan.functions[i].buffer_bounds;
            if (cert && !verify(tir.types, tir.functions[i], *cert)) return false;
        }
    } catch (const std::logic_error&) {
        return false;
    }
    return true;
}

} // namespace taipan
