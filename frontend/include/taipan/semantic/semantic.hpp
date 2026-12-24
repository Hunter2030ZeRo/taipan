#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <set>
#include "taipan/semantic/model.hpp"
#include "taipan/syntax/ast.hpp"
#include "taipan/semantic/symbols.hpp"

namespace taipan {
class GenericContext;
struct HostedFunction;

class Semantic {
public:
    explicit Semantic(const Ast& ast, GenericContext* generics = nullptr) : ast_(ast), generics_(generics) {}
    [[nodiscard]] SemanticModel analyze(const BodyReplay& replay = {});
private:
    const Ast& ast_;
    GenericContext* generics_{};
    void specialize(AstExprId id, std::optional<TypeId> expected = {});
    [[noreturn]] void specialize_lambda(const AstCallExpr& call, const AstLambdaExpr& lambda, Span span);
    void check_lambda_capture(TypeId type, Span span) const;
    AstNamedType type_argument(TypeId type, Span span) const;
    void generic_bounds();
    SemanticModel model_;
    std::unordered_map<std::string, FunctionSymbol> functions_;
    std::unordered_map<std::string, LocalSymbol> locals_;
    std::uint32_t next_symbol_{};
    std::map<std::string, AstStructId> struct_names_;
    std::map<std::string, AstProtoId> proto_names_;
    std::map<TypeId, AstStructId> struct_types_;
    std::map<std::string, AstEnumId> enum_names_;
    std::map<TypeId, AstEnumId> enum_types_;
    TypeId function_return_{};
    bool is_result(TypeId type) const;
    std::map<SymbolId, TypeId> narrowed_;
    std::optional<TypeId> self_type_;
    std::optional<SymbolId> receiver_;
    std::map<std::string, TypeId> foreign_types_;
    std::map<std::string, TypeId> foreign_opaque_types_;
    std::set<std::string> resolving_foreign_types_;
    void check_import_alias(std::string_view name, Span span) const;
    void declarations();
    FunctionSymbol signature(const AstFunction& function, AstFunctionId id);
    std::string function_name(const AstFunction& function) const;
    bool follows(TypeId type, const std::string& protocol) const;
    const FunctionSymbol& sequence_method(TypeId type, const std::string& method) const;
    FunctionSymbol vector_method(TypeId owner, const std::string& name, Span span);
    const FunctionSymbol* member_function(const AstMemberExpr& member);
    std::optional<TypeId> member_owner(AstExprId id);
    TypeId resolve_type(const AstNamedType& type);
    void enum_layout(TypeId type, std::map<TypeId, unsigned>& state,
                     const std::function<void(AstStructId)>& layout_struct, Span span = {});
    std::optional<EnumConstructInfo> enum_constructor(AstExprId id);
    TypeId construct_enum(AstExprId id, const EnumConstructInfo& constructor);
    unsigned match_statement(AstStmtId id, const AstMatchStmt& source, TypeId return_type);
    void refine_condition(AstExprId id, bool truth);
    std::optional<TypeId> known_type(AstExprId id);
    TypeId literal_context(AstExprId id) const;
    TypeId hosted_type(const HostedFunction& fn, Span span);
    std::vector<TypeId> hosted_arguments(const HostedFunction& fn, const AstCallExpr& call, Span span);
    std::optional<TypeId> builtin_type(BuiltinId builtin, std::string_view name, const AstCallExpr& call);
    TypeId builtin_expression(AstExprId id, BuiltinId builtin, std::string_view name, std::optional<TypeId> expected);
    TypeId task_call_type(std::string_view name, const AstCallExpr& call);
    TypeId task_expression(AstExprId id, std::string_view name, std::optional<TypeId> expected);
    void task_access();
    std::optional<AstExprId> scoped_creation_;
    void handle_read(AstExprId id, TypeId type, std::string_view message);
    std::optional<std::string_view> constant_string(AstExprId id) const;
    std::optional<bool> constant_boolean(AstExprId id) const;
    const AstArrayExpr* constant_array(AstExprId id) const;
    struct IntegerConstant { std::uint64_t bits; TypeId type; };
    std::uint64_t parse_integer(const AstIntegerExpr& literal, TypeId type, Span span) const;
    std::optional<std::uint32_t> constant_character(AstExprId id) const;
    std::optional<IntegerConstant> constant_integer(AstExprId id) const;
    std::optional<double> constant_float(AstExprId id) const;
    void validate_integer_constant(AstExprId id) const;
    TypeId expression(AstExprId id, std::optional<TypeId> expected = {});
    void require_type(TypeId actual, TypeId expected, Span span) const;
    unsigned loop_depth_{};
    unsigned unsafe_depth_{};
    std::set<std::string> assigned_names_;
    std::set<SymbolId> read_guards_;
    void check_guard_rebind(SymbolId symbol, Span span) const;
    std::map<SymbolId, AstExprId> constant_initializers_;
    unsigned statements(const std::vector<AstStmtId>& body, TypeId return_type);
    TypeId range(AstExprId id);
    TypeId array_literal_type(const AstArrayExpr& array, Span span);
    void array_element_type(TypeId element, Span span) const;
    void array_index(AstExprId object, AstExprId index);
    std::optional<BuiltinId> layout_query(AstExprId callee) const;
    std::optional<std::pair<BuiltinId, TypeId>> pointer_constructor(AstExprId callee);
    std::optional<TypeId> storage_constructor(AstExprId callee);
    std::optional<std::uint64_t> sequence_length(AstExprId id) const;
    void indexed_assignment(AstStmtId id, AstExprId target);
    std::optional<FieldPlaceInfo> field_place(AstExprId id) const;
    void receiver_effects();
    void buffer_access();
    void pointer_access();
    void check_runtime_symbols(Span span) const;
};

}
