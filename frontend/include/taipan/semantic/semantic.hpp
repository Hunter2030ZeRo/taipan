#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include "taipan/semantic/model.hpp"
#include "taipan/syntax/ast.hpp"
#include "taipan/semantic/symbols.hpp"

namespace taipan {

class Semantic {
public:
    explicit Semantic(const Ast& ast) : ast_(ast) {}
    [[nodiscard]] SemanticModel analyze();
private:
    const Ast& ast_;
    SemanticModel model_;
    std::unordered_map<std::string, FunctionSymbol> functions_;
    std::unordered_map<std::string, LocalSymbol> locals_;
    std::uint32_t next_symbol_{};
    TypeId resolve_type(const AstNamedType& type) const;
    std::optional<TypeId> known_type(AstExprId id) const;
    TypeId expression(AstExprId id, std::optional<TypeId> expected = {});
    void require_type(TypeId actual, TypeId expected, Span span) const;
    bool statements(const std::vector<AstStmtId>& body, TypeId return_type);
};

}
