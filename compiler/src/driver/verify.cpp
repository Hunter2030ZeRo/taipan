#include "driver/verify.hpp"
#include "taipan/support/diagnostic.hpp"

#include <llvm/Support/JSON.h>
#include <llvm/Support/FormatVariadic.h>
#include <sstream>
#ifdef TAIPAN_HAS_Z3
#include <z3++.h>
#include <bit>
#include <map>
#include <set>
#endif

namespace taipan {
namespace {
std::string contract_name(const TirFunction& fn) {
    return fn.name.substr(std::string_view(".contract.").size());
}

struct Verdict {
    std::string status;
    std::string message;
    std::optional<Span> span{};
    std::string counterexample{};
};

#ifdef TAIPAN_HAS_Z3
using z3::expr;
struct Unsupported {
    const char* reason;
};

struct State {
    expr path;
    std::map<unsigned, expr> values, places;
    std::set<unsigned> visited;
};

struct Failure {
    expr condition;
    const char* reason;
    Span span;
};

// Symbolically execute acyclic scalar TIR. Nothing is assumed about a callee:
// execute its actual body, or decline to prove this contract.
struct Verifier {
    const Tir& tir;
    z3::context ctx;
    std::vector<Failure> failures;
    unsigned budget = 12000;

    explicit Verifier(const Tir& tir) : tir(tir) {}

    void check(State& s, const expr& ok, const char* reason, Span span) {
        failures.push_back({s.path && !ok, reason, span});
        s.path = s.path && ok;
    }

    expr binary(State& s, BinaryOp op, TypeId type, expr x, expr y, Span span) {
        const bool sign = tir.types.integer_signed(type);
        const auto width = tir.types.integer_width(type);
        switch (op) {
        case BinaryOp::Equal:
            return x == y;
        case BinaryOp::NotEqual:
            return x != y;
        case BinaryOp::Less:
            return sign ? x < y : z3::ult(x, y);
        case BinaryOp::Greater:
            return sign ? x > y : z3::ugt(x, y);
        case BinaryOp::LessEqual:
            return sign ? x <= y : z3::ule(x, y);
        case BinaryOp::GreaterEqual:
            return sign ? x >= y : z3::uge(x, y);
        case BinaryOp::Add:
        case BinaryOp::Subtract:
        case BinaryOp::Multiply: {
            // Compute in double width and require lossless narrowing.
            auto widen = [&](expr v) { return sign ? z3::sext(v, width) : z3::zext(v, width); };
            auto a = widen(x), b = widen(y);
            auto wide = op == BinaryOp::Add ? a + b : op == BinaryOp::Subtract ? a - b : a * b;
            auto value = wide.extract(width - 1, 0);
            check(s, widen(value) == wide, "integer overflow", span);
            return value;
        }
        case BinaryOp::FloorDivide:
        case BinaryOp::Modulo: {
            check(s, y != 0, "division by zero", span);
            if (!sign) return op == BinaryOp::Modulo ? z3::urem(x, y) : z3::udiv(x, y);
            // Taipan rounds toward minus infinity. Signed remainder follows the divisor.
            auto rem = z3::srem(x, y);
            auto adjust = (rem != 0) && ((x < 0) != (y < 0));
            if (op == BinaryOp::Modulo) return z3::ite(adjust, rem + y, rem);
            check(s, !((x == ctx.bv_val(uint64_t(1) << (width - 1), width)) && (y == -1)), "integer overflow",
                  span);
            auto q = x / y;
            return z3::ite(adjust, q - 1, q);
        }
        case BinaryOp::BitAnd:
            return x & y;
        case BinaryOp::BitOr:
            return x | y;
        case BinaryOp::BitXor:
            return x ^ y;
        case BinaryOp::ShiftLeft:
        case BinaryOp::ShiftRight: {
            auto bits = y.get_sort().bv_size();
            check(s, z3::ult(y, ctx.bv_val(width, bits)), "invalid shift", span);
            if (bits > width) y = y.extract(width - 1, 0);
            if (bits < width) y = z3::zext(y, width - bits);
            if (op == BinaryOp::ShiftLeft) return z3::shl(x, y);
            return sign ? z3::ashr(x, y) : z3::lshr(x, y);
        }
        default:
            throw Unsupported{"unsupported operator"};
        }
    }

    expr evaluate(State& s, const TirFunction& fn, const TirValue& v, unsigned depth) {
        const auto& k = v.kind;
        auto get = [&](ValueId id) { return s.values.at(id.value); };
        auto type = [&](ValueId id) { return fn.values.at(id.value).type; };
        if (!tir.types.is_integer(v.type) && v.type != tir.types.boolean() && v.type != tir.types.void_type())
            throw Unsupported{"unsupported value type"};
        if (auto* lit = std::get_if<TirInteger>(&k)) return ctx.bv_val(lit->value, tir.types.integer_width(v.type));
        if (auto* lit = std::get_if<TirBool>(&k)) return ctx.bool_val(lit->value);
        if (auto* read = std::get_if<TirRead>(&k)) return s.places.at(read->place.value);
        if (auto* neg = std::get_if<TirNegate>(&k))
            return binary(s, BinaryOp::Subtract, v.type, ctx.bv_val(0, tir.types.integer_width(v.type)),
                          get(neg->operand), v.span);
        if (auto* inv = std::get_if<TirBitNot>(&k)) return ~get(inv->operand);
        if (auto* b = std::get_if<TirBinary>(&k))
            return binary(s, b->op, type(b->lhs), get(b->lhs), get(b->rhs), v.span);
        if (auto* call = std::get_if<TirCall>(&k)) {
            std::vector<expr> args;
            for (auto id : call->arguments)
                args.push_back(get(id));
            return execute(tir.functions.at(call->function.value), args, s.path, depth + 1);
        }
        if (auto* call = std::get_if<TirBuiltinCall>(&k)) {
            const auto& args = call->arguments;
            if (call->builtin == BuiltinId::Assert) {
                check(s, get(args.at(0)), depth ? "assertion failed" : "@ensures failed", v.span);
                return ctx.bool_val(true);
            }
            if (call->builtin == BuiltinId::Min || call->builtin == BuiltinId::Max) {
                auto best = get(args.at(0));
                for (std::size_t i = 1; i < args.size(); ++i) {
                    auto other = get(args[i]);
                    auto op = call->builtin == BuiltinId::Min ? BinaryOp::Less : BinaryOp::Greater;
                    best = z3::ite(binary(s, op, v.type, best, other, v.span), best, other);
                }
                return best;
            }
            if (call->builtin == BuiltinId::Abs) {
                auto x = get(args.at(0));
                if (!tir.types.integer_signed(v.type)) return x;
                auto neg = binary(s, BinaryOp::Subtract, v.type, ctx.bv_val(0, tir.types.integer_width(v.type)), x,
                                  v.span);
                return z3::ite(x < 0, neg, x);
            }
        }
        throw Unsupported{"unsupported operation"};
    }

    expr execute(const TirFunction& fn, const std::vector<expr>& args, expr& path, unsigned depth) {
        if (fn.foreign || fn.mutates_receiver) throw Unsupported{"external or mutating call"};
        if (depth > 32) throw Unsupported{"recursion or call depth limit"};
        State initial{path, {}, {}, {}};
        for (unsigned i = 0; i < fn.places.size(); ++i)
            if (auto param = fn.places[i].parameter) initial.places.emplace(i, args.at(*param));
        std::vector<std::pair<BlockId, State>> pending;
        pending.emplace_back(fn.entry, std::move(initial));
        auto reachable = ctx.bool_val(false);
        std::optional<expr> result;
        while (!pending.empty()) {
            auto [id, s] = std::move(pending.back());
            pending.pop_back();
            if (!s.visited.insert(id.value).second) throw Unsupported{"loop requires an invariant"};
            const auto& block = fn.blocks.at(id.value);
            if (budget <= block.instructions.size()) throw Unsupported{"verification budget exhausted"};
            budget -= 1 + block.instructions.size();
            for (const auto& item : block.instructions) {
                if (auto* value = std::get_if<ValueId>(&item))
                    s.values.emplace(value->value, evaluate(s, fn, fn.values.at(value->value), depth));
                else if (auto* set = std::get_if<TirAssign>(&item))
                    s.places.insert_or_assign(set->place.value, s.values.at(set->value.value));
                else
                    throw Unsupported{"pointer store"};
            }
            if (auto* br = std::get_if<TirBranch>(&block.terminator)) {
                auto cond = s.values.at(br->condition.value);
                auto no = s;
                no.path = s.path && !cond;
                s.path = s.path && cond;
                pending.emplace_back(br->no, std::move(no));
                pending.emplace_back(br->yes, std::move(s));
            } else if (auto* jump = std::get_if<TirJump>(&block.terminator)) {
                pending.emplace_back(jump->target, std::move(s));
            } else {
                const auto& ret = std::get<TirReturn>(block.terminator);
                auto val = ret.value ? s.values.at(ret.value->value) : ctx.bool_val(true);
                result = result ? z3::ite(s.path, val, *result) : val;
                reachable = reachable || s.path;
            }
        }
        if (!result) throw Unsupported{"no return path"};
        path = reachable;
        return *result;
    }

    Verdict run(const TirFunction& fn) {
        const auto name = contract_name(fn);
        std::vector<expr> inputs;
        for (auto type : fn.parameters) {
            auto key = "arg" + std::to_string(inputs.size());
            if (type == tir.types.boolean())
                inputs.push_back(ctx.bool_const(key.c_str()));
            else if (auto width = tir.types.integer_width(type))
                inputs.push_back(ctx.bv_const(key.c_str(), width));
            else
                throw Unsupported{"non-scalar input"};
        }
        auto path = ctx.bool_val(true);
        auto accepted = execute(fn, inputs, path, 0);
        z3::solver solver(ctx);
        solver.set("timeout", 5000u);
        auto bad = ctx.bool_val(false);
        for (const auto& failure : failures)
            bad = bad || failure.condition;
        solver.add(bad);
        const auto status = solver.check();
        if (status == z3::unknown) throw Unsupported{"solver limit"};
        if (status == z3::sat) {
            auto model = solver.get_model();
            std::ostringstream report;
            report << "FAILED " << name;
            Span span{};
            for (const auto& failure : failures)
                if (model.eval(failure.condition, true).is_true()) {
                    span = failure.span;
                    report << " (" << failure.reason << " at source byte " << failure.span.start << ")";
                    break;
                }
            std::ostringstream example;
            example << "[";
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                if (i) example << ',';
                auto val = model.eval(inputs[i], true);
                if (val.is_bool())
                    example << (val.is_true() ? "true" : "false");
                else if (tir.types.integer_signed(fn.parameters[i]))
                    example << std::bit_cast<int64_t>(
                        z3::sext(val, 64 - val.get_sort().bv_size()).simplify().get_numeral_uint64());
                else
                    example << val.get_numeral_uint64();
            }
            example << "]";
            return {"FAILED", report.str() + " counterexample " + example.str(), span, example.str()};
        }
        // Reject vacuous success if every input was filtered out.
        solver.reset();
        solver.set("timeout", 5000u);
        solver.add(path && accepted);
        const auto domain = solver.check();
        if (domain == z3::unknown) throw Unsupported{"solver limit"};
        if (domain == z3::unsat) return {"EMPTY", "EMPTY " + name + " (unsatisfiable preconditions)"};
        return {"PROVED", "PROVED " + name};
    }
};
#endif

Verdict verify(const Tir& tir, const TirFunction& fn) {
#ifdef TAIPAN_HAS_Z3
    try {
        return Verifier(tir).run(fn);
    } catch (const Unsupported& e) {
        return {"UNKNOWN", "UNKNOWN " + contract_name(fn) + " (" + e.reason + ")"};
    } catch (const z3::exception& e) {
        return {"UNKNOWN", "UNKNOWN " + contract_name(fn) + " (" + e.msg() + ")"};
    }
#else
    (void)tir;
    return {"UNKNOWN", "UNKNOWN " + contract_name(fn) + " (rebuild taipanc with Z3)"};
#endif
}
} // namespace

std::string verify_contracts(const Tir& tir, std::size_t count, std::string* json, const SourceMap& sources) {
    llvm::json::Array results;
    std::ostringstream out;
    std::optional<Span> first_failure;
    for (std::size_t i = tir.functions.size() - count; i < tir.functions.size(); ++i) {
        const auto verdict = verify(tir, tir.functions[i]);
        if (json) {
            const auto where = sources.locate(verdict.span.value_or(tir.functions[i].places.front().span));
            llvm::json::Object record{{"name", contract_name(tir.functions[i])}, {"status", verdict.status},
                                      {"message", verdict.message}, {"path", where.path},
                                      {"line", where.line}, {"column", where.column}};
            // Keep the exact JSON input as text. JavaScript numbers cannot represent all u64 values.
            if (!verdict.counterexample.empty()) record["counterexample"] = verdict.counterexample;
            results.push_back(std::move(record));
        }
        if (verdict.status != "PROVED" && !first_failure)
            first_failure = verdict.span.value_or(tir.functions[i].places.front().span);
        out << verdict.message << '\n';
    }
    if (json && count) {
        llvm::json::Object report{{"version", 1}, {"source", sources.files.front().path}, {"contracts", std::move(results)}};
        *json = llvm::formatv("{0}", llvm::json::Value(std::move(report))).str();
    }
    if (first_failure)
        throw DiagnosticError(DiagnosticKind::Semantic, "not all contracts were proved\n" + out.str(), *first_failure);
    return out.str();
}
} // namespace taipan
