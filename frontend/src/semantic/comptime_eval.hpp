#pragma once

#include "taipan/semantic/comptime.hpp"
#include "taipan/support/diagnostic.hpp"
#include "comptime_scalar.hpp"
#include "alloc.hpp"
#include <set>

namespace taipan::ct {
inline bool storage(std::string_view name) {
    return name == "Vec" || name == "Buffer" || name == alloc::box.symbol;
}

[[noreturn]] inline void fail(Span span, std::string message) {
    throw DiagnosticError(DiagnosticKind::Semantic, "comptime: " + message, span);
}

// Only closed, serializable values cross the evaluation boundary. No pointer
// or compiler process address is representable in a computed result.
struct Value {
    AstNamedType type;
    std::uint64_t bits{};
    std::vector<Value> fields{};
    std::string text{};
    Scalar scalar_value(Span span) const;
};
struct Binding {
    Value value;
    bool frozen{};
    bool written{};
    bool narrowed{};
    bool storage_alias{};
};
// Field paths remain valid if evaluating an argument or RHS replaces a
// parent aggregate. Never hold a reference into its fields during eval().
struct Place {
    Binding* root{};
    std::vector<std::size_t> fields;
    bool conflict{};
    Value& get() const;
    bool overlaps(const Place& other) const;
};
using Scope = std::map<std::string, Binding>;
struct Frame {
    Scope locals;
    ComptimeBindings parameters;
    AstNamedType result{"None", {}};
    std::vector<Place> receivers;
    std::set<std::uint64_t> borrowed_storage;
    bool aliases_storage(const Value& value) const;
};

// A failed try exits the current evaluated function, including nested expressions.
struct Propagate { Value error; };

enum class Exit { Next, Break, Continue, Return };
enum class Read { Value, Projection };
struct Flow {
    Exit exit{Exit::Next};
    Value value{AstNamedType{"", {}}};
};

void check_type(const AstNamedType& type, const AstNamedType& expected, Span span);

struct Evaluator {
    explicit Evaluator(const Ast& ast) : ast(ast) {}
    const Ast& ast;
    Scope globals;
    void load_globals();
    const Binding* lookup(const Frame& frame, const std::string& name) const;
    AstNamedType resolve(Frame& frame, AstNamedType type);
    AstNamedType argument(Frame& frame, AstNamedType arg, const AstNamedType& expected);
    Value eval(Frame& frame, AstExprId id, AstNamedType expected = {"auto", {}}, Read read = Read::Value);
    Flow block(Frame& frame, const std::vector<AstStmtId>& body, bool scoped = true);
    void declare(Frame& frame, const AstVariableStmt& variable, Span span);
    const AstEnum* enumeration(const std::string& name) const;
    const AstStruct* structure(const std::string& name) const;
    void charge(Span span, std::size_t cost = 1);
    void validate_value_type(Frame& frame, const AstNamedType& type);
    static Value scalar_value(Scalar value, Span span);
    static Value parameter(const AstNamedType& arg);
private:
    std::optional<Value> enum_value(Frame& frame, const AstMemberExpr& member, const AstCallExpr* call,
                                    Span span, const AstNamedType& expected);
    Flow match(Frame& frame, const AstMatchStmt& stmt, Span span);
    Value vector_slice(Frame& frame, Value source, const AstSliceExpr& slice, Span span);
    Value vector_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span);
    Value buffer_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span);
    const Value* named_sequence(const Frame& frame, AstExprId id);
    void box_store(Frame& frame, const AstPointerAssignStmt& stmt, Span span);
    Value text_value(std::string text, Span span);
    Value text_binary(BinaryOp op, const Value& left, const Value& right, Span span);
    Value text_index(Frame& frame, const Value& value, AstExprId key, Span span);
    Value text_slice(Frame& frame, const Value& value, const AstSliceExpr& slice, Span span);
    Value text_method(Frame& frame, const Value& receiver, const std::string& name, const AstCallExpr& call, Span span);
    std::size_t text_length(const Value& value, Span span);
    Binding* narrow_optional(Frame& frame, AstExprId id);
    void narrow(Frame& frame, AstExprId condition, bool truth);
    // Storage and Slice bits name a compiler-local revision, never an address.
    // Rebinding keeps snapshots alive. A subsequent read of an alias after
    // in-place mutation is a conflict, even across a slice projection.
    std::uint64_t next_storage_{1};
    std::set<std::uint64_t> invalid_storage_;
    void mutate_storage(const Frame& frame, Binding& owner, Span span);
    Place begin_update(Frame& frame, AstExprId id, std::string_view type, Span span);
    void finish_update(Frame& frame, const Place& place, Span span);
    std::size_t remaining_ = 1'000'000;
    unsigned depth_{};
    const AstFunction* function(const std::string& name) const;
    Value evaluate(Frame& frame, const AstExpr& expr, const AstNamedType& expected, Read read);
    Value call(Frame& frame, const AstCallExpr& call, Span span, const AstNamedType& expected);
    void infer_call(Frame& frame, const AstFunction& target, const std::vector<AstExprId>& args,
                    const AstNamedType& expected, ComptimeBindings& bindings, std::vector<std::optional<Value>>& evaluated);
    Value construct(Frame& frame, const AstStruct& structure, const AstCallExpr& call, Span span,
                    const AstTypeApplyExpr* applied, const AstNamedType& expected);
    AstNamedType type_hint(const Frame& frame, AstExprId id) const;
    std::string hint(const Frame& frame, AstExprId id) const { return type_hint(frame, id).name; }
    std::size_t field(const Value& value, const std::string& name, Span span) const;
    std::size_t index(Frame& frame, const Value& value, AstExprId key);
    std::optional<Place> destination(Frame& frame, AstExprId id, bool allow_index);
    void assign(Frame& frame, const Place& place, Value value, Span span);
    const AstFunction* method(const AstStruct& owner, const std::string& name) const;
    Value member_call(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span);
    Value invoke(Frame& frame, Frame& nested, const AstFunction& target, const AstCallExpr& call, Span span,
                 std::vector<std::optional<Value>> evaluated = {});
    bool float_literal(AstExprId id) const;
    Value numeric_builtin(Frame& frame, const std::string& name, const std::vector<AstExprId>& args,
                          const AstNamedType& expected, Span span);
    Value builtin(Frame& frame, const std::string& name, const std::vector<AstExprId>& args, Span span);
    Flow loop(Frame& frame, const AstForStmt& stmt, Span span);
    Flow execute(Frame& frame, const AstStmt& stmt);
    std::pair<std::uint64_t, std::uint64_t> layout(Frame& frame, AstNamedType type);
};
}
