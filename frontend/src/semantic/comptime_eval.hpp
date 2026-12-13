#pragma once

#include "taipan/semantic/comptime.hpp"
#include "taipan/support/diagnostic.hpp"
#include "comptime_scalar.hpp"
#include <set>

namespace taipan::ct {
[[noreturn]] inline void fail(Span span, std::string message) {
    throw DiagnosticError(DiagnosticKind::Semantic, "comptime: " + message, span);
}

// Only closed, serializable values cross the evaluation boundary. No pointer
// or compiler process address is representable in a computed result.
struct Value {
    AstNamedType type;
    std::uint64_t bits{};
    std::vector<Value> fields{};
    Scalar scalar_value(Span span) const;
};
struct Binding { Value value; bool frozen{}; };
using Scope = std::map<std::string, Binding>;
struct Frame {
    Scope locals;
    ComptimeBindings parameters;
    AstNamedType result{"None", {}};
};

enum class Exit { Next, Break, Continue, Return };
struct Flow {
    Exit exit{Exit::Next};
    Value value{AstNamedType{"None", {}}};
};

struct Evaluator {
    explicit Evaluator(const Ast& ast) : ast(ast) {}
    const Ast& ast;
    Scope globals;
    void load_globals();
    const Binding* lookup(const Frame& frame, const std::string& name) const;
    AstNamedType resolve(Frame& frame, AstNamedType type);
    AstNamedType argument(Frame& frame, AstNamedType arg, const AstNamedType& expected);
    Value eval(Frame& frame, AstExprId id, AstNamedType expected = {"auto", {}});
    Flow block(Frame& frame, const std::vector<AstStmtId>& body, bool scoped = true);
    void declare(Frame& frame, const AstVariableStmt& variable, Span span);
    const AstStruct* structure(const std::string& name) const;
    void charge(Span span, std::size_t cost = 1);
    static Value scalar_value(Scalar value, Span span);
    static Value parameter(const AstNamedType& arg);
private:
    std::size_t remaining_ = 1'000'000;
    unsigned depth_{};
    const AstFunction* function(const std::string& name) const;
    Value evaluate(Frame& frame, const AstExpr& expr, const AstNamedType& expected);
    Value call(Frame& frame, const AstCallExpr& call, Span span, const AstNamedType& expected);
    void infer_call(Frame& frame, const AstFunction& target, const std::vector<AstExprId>& args,
                    const AstNamedType& expected, ComptimeBindings& bindings, std::vector<std::optional<Value>>& evaluated);
    Value construct(Frame& frame, const AstStruct& structure, const AstCallExpr& call, Span span,
                    const AstTypeApplyExpr* applied, const AstNamedType& expected);
    std::string hint(const Frame& frame, AstExprId id) const;
    std::size_t field(const Value& value, const std::string& name, Span span) const;
    std::size_t index(Frame& frame, const Value& value, AstExprId key);
    Value& destination(Frame& frame, AstExprId id);
    Flow loop(Frame& frame, const AstForStmt& stmt, Span span);
    Flow execute(Frame& frame, const AstStmt& stmt);
    std::pair<std::uint64_t, std::uint64_t> layout(Frame& frame, AstNamedType type);
};
}
