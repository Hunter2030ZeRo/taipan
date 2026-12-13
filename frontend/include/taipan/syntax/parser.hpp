#pragma once

#include <cstddef>
#include <vector>
#include <set>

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
  bool attribute_argument_{};
  std::set<std::string> value_names_;
  bool type_application_base(AstExprId id) const;

  [[nodiscard]]
  const Token &current() const;

  [[nodiscard]]
  bool at(TokenKind kind, std::size_t offset = 0) const;

  Token advance();

  Token expect(TokenKind kind, const char *message);

  std::vector<AstAttribute> parse_attributes();
  void parse_import();
  void parse_module_import();
  AstFunctionId parse_function(std::vector<AstAttribute> attributes,
                               std::optional<AstStructId> owner = {});
  AstFunction parse_signature(bool member);
  void parse_struct(std::vector<AstAttribute> attributes);
  void parse_proto(std::vector<AstAttribute> attributes);
  void parse_enum(std::vector<AstAttribute> attributes);
  AstStmtId parse_match();

  [[nodiscard]]
  AstNamedType parse_type();
  AstNamedType parse_generic_argument();
  std::vector<AstGenericParameter> parse_generics();

  [[nodiscard]]
  std::vector<AstParameter> parse_parameters(bool member);

  AstStmtId parse_statement();
  AstStmtId parse_comptime();
  AstStmtId parse_variable();
  AstStmtId parse_assignment();
  AstStmtId parse_return();
  AstStmtId parse_if();
  AstStmtId parse_while();
  AstStmtId parse_for();
  std::vector<AstStmtId> parse_loop_else();
  AstStmtId parse_conditional(TokenKind keyword);
  std::vector<AstStmtId> parse_block();

  AstExprId parse_expression();
  AstExprId parse_or();
  AstExprId parse_and();
  AstExprId parse_not();
  AstExprId parse_comparison();
  AstExprId parse_bit_or();
  AstExprId parse_bit_xor();
  AstExprId parse_bit_and();
  AstExprId parse_shift();
  AstExprId parse_additive();
  AstExprId parse_multiplicative();
  AstExprId parse_unary();
  AstExprId parse_postfix();
  AstExprId parse_primary();

  [[nodiscard]]
  std::pair<std::vector<AstExprId>, std::vector<std::string>> parse_arguments();
};

} // namespace taipan
