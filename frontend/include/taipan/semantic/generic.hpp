#pragma once
#include "taipan/syntax/ast.hpp"
#include <map>
#include <functional>
#include <set>

namespace taipan {
struct GenericRestart {};

// Return false for dependent expressions that must be checked after inference.
// Both ordinary specialization and compile-time calls use these length rules.
bool infer_extent(const Ast& ast, const std::vector<AstGenericParameter>& parameters,
                  const AstNamedType& formal, std::uint64_t length, Span span,
                  std::map<std::string, AstNamedType>& bindings);
struct GenericInstance {
    std::string name;
    std::vector<AstGenericParameter> parameters;
    std::vector<AstNamedType> arguments;
    Span span;
};

// Source declarations remain immutable. Instances have independent expression IDs
// and original source spans, so annotations never leak across substitutions.
class GenericContext {
public:
    GenericContext(Ast& ast);
    std::optional<std::string> type(const AstNamedType& named);
    const AstFunction* function(std::string_view name) const;
    const AstStruct* structure(std::string_view name) const;
    const AstEnum* enumeration(std::string_view name) const;
    bool is_result(AstEnumId id) const { return results_.contains(id); }
    std::string instantiate(const AstFunction& function, const std::vector<AstNamedType>& arguments);
    [[noreturn]] void instantiate_lambda(AstExprId callee, AstFunction function, AstExprId body);
    const std::vector<GenericInstance>& instances() const { return instances_; }
    static AstNamedType substitute(AstNamedType type, const std::map<std::string, AstNamedType>& bindings);
    static std::string spelling(const AstNamedType& type);
    const Ast& source() const { return source_; }
    const std::map<Span, Span>& method_uses() const { return method_uses_; }
    bool standard_protocol(const std::string& name) const { return standard_protocols_.contains(name); }
    bool computed_index(AstExprId id) const { return computed_indices_.contains(id); }
    void project_index(AstExprId id, std::string field);
    AstExprId sequence_call(AstExprId id, AstExprId receiver, std::string method,
                                   std::vector<AstExprId> args, std::optional<AstStmtId> assignment = {});
    void rewrite(AstExprId id, AstExprKind kind) { ast_.edit_expr(id).kind = std::move(kind); }
private:
    Ast& ast_;
    std::shared_ptr<Ast> source_storage_;
    const Ast& source_;
    std::map<std::string, unsigned> kinds_;
    std::map<std::string, std::string> cache_;
    std::vector<GenericInstance> instances_;
    bool standard_result_{};
    std::set<std::string> standard_protocols_;
    std::set<AstEnumId> results_;
    std::set<AstExprId> computed_indices_;
    std::map<std::string, AstNamedType> bind(const std::vector<AstGenericParameter>& parameters,
                                           const std::vector<AstNamedType>& arguments, Span span) const;
    AstExprId expression(AstExprId id, const std::map<std::string, AstNamedType>& bindings);
    std::vector<AstStmtId> body(const std::vector<AstStmtId>& source, const std::map<std::string, AstNamedType>& bindings);
    AstFunction clone(AstFunction function, const std::map<std::string, AstNamedType>& bindings);
    std::map<Span, Span> method_uses_;
    void validate_contracts();
};
}
