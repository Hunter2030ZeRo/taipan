#pragma once

#include <cstddef>
#include <vector>

#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/ast.hpp"
#include "taipan/syntax/token.hpp"

namespace taipan {

class Parser {
public:
  explicit Parser(std::vector<Token> tokens);

  [[nodiscard]]
  Ast parse();

private:
  std::vector<Token> tokens_;
  std::size_t position_{};
  Ast ast_;

  [[nodiscard]]
  const Token &current() const;

  [[nodiscard]]
  bool at(TokenKind kind, std::size_t offset = 0) const;

  Token advance();

  Token expect(TokenKind kind, const char *message);

  AstFunctionId parse_function();

  [[nodiscard]]
  AstNamedType parse_type();

  [[nodiscard]]
  std::vector<AstParameter> parse_parameters();

  AstStmtId parse_statement();
  AstStmtId parse_variable();
  AstStmtId parse_return();
  AstStmtId parse_if();
  std::vector<AstStmtId> parse_block();

  AstExprId parse_expression();
  AstExprId parse_comparison();
  AstExprId parse_additive();
  AstExprId parse_multiplicative();
  AstExprId parse_postfix();
  AstExprId parse_primary();

  [[nodiscard]]
  std::vector<AstExprId> parse_arguments();
};

} // namespace taipan
