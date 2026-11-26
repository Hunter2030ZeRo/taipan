#pragma once
#include "taipan/syntax/ast.hpp"
#include <map>
#include <functional>

namespace taipan {
struct GenericRestart {};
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
    std::string instantiate(const AstFunction& function, const std::vector<AstNamedType>& arguments);
    const std::vector<GenericInstance>& instances() const { return instances_; }
    AstNamedType substitute(AstNamedType type, const std::map<std::string, AstNamedType>& bindings) const;
    static std::string spelling(const AstNamedType& type);
    const Ast& source() const { return source_; }
    void rewrite(AstExprId id, AstExprKind kind) { ast_.edit_expr(id).kind = std::move(kind); }
private:
    Ast& ast_;
    std::shared_ptr<Ast> source_storage_;
    const Ast& source_;
    std::map<std::string, unsigned> kinds_;
    std::map<std::string, std::string> cache_;
    std::vector<GenericInstance> instances_;
    std::map<std::string, AstNamedType> bind(const std::vector<AstGenericParameter>& parameters,
                                           const std::vector<AstNamedType>& arguments, Span span) const;
    AstExprId expression(AstExprId id, const std::map<std::string, AstNamedType>& bindings);
    std::vector<AstStmtId> body(const std::vector<AstStmtId>& source, const std::map<std::string, AstNamedType>& bindings);
    AstFunction clone(AstFunction function, const std::map<std::string, AstNamedType>& bindings);
    void validate_contracts() const;
};
}
