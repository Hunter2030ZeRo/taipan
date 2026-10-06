#include "taipan/syntax/parser.hpp"

#include <charconv>
#include <cstdint>
#include <iostream>
#include <string>
#include <system_error>
#include <utility>

namespace taipan {

Parser::Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {
  if (tokens_.empty() || tokens_.back().kind != TokenKind::Eof) {
    throw DiagnosticError(DiagnosticKind::Internal,
                          "parser requires EOF-terminated tokens", {});
  }
}

const Token &Parser::current() const { return tokens_.at(position_); }

bool Parser::at(TokenKind kind, std::size_t offset) const {
  const auto index = position_ + offset;
  return index < tokens_.size() && tokens_[index].kind == kind;
}

Token Parser::advance() {
  Token token = current();

  if (position_ + 1 < tokens_.size()) {
    ++position_;
  }

  return token;
}

Token Parser::expect(TokenKind kind, const char *message) {
  if (!at(kind)) {
    throw DiagnosticError(DiagnosticKind::Parse, message, current().span);
  }

  return advance();
}

Ast Parser::parse() {
  while (!at(TokenKind::Eof)) {
    (void)parse_function();
  }

  return std::move(ast_);
}

AstFunctionId Parser::parse_function() {
  std::vector<AstAttribute> attributes;
  while (at(TokenKind::At)) {
    const auto start = advance();
    const auto name = expect(TokenKind::Identifier, "expected attribute name");
    std::vector<AstExprId> arguments;
    if (at(TokenKind::LBracket)) {
      advance();
      while (!at(TokenKind::RBracket)) {
        arguments.push_back(parse_expression());
        if (!at(TokenKind::Comma))
          break;
        advance();
      }
      expect(TokenKind::RBracket, "expected `]` after attribute arguments");
    }
    const auto end =
        expect(TokenKind::Newline, "expected newline after attribute");
    attributes.push_back(
        {name.text, std::move(arguments), {start.span.start, end.span.end}});
  }
  const Token start = expect(TokenKind::Def, "expected `def`");

  const Token name = expect(TokenKind::Identifier, "expected function name");

  expect(TokenKind::LParen, "expected `(`");

  std::vector<AstParameter> parameters = parse_parameters();

  expect(TokenKind::RParen, "expected `)`");

  expect(TokenKind::Arrow, "expected `->`");

  AstNamedType return_type = parse_type();

  expect(TokenKind::Colon, "expected `:`");

  std::vector<AstStmtId> body = parse_block();
  const auto end = tokens_.at(position_ - 1).span.end;

  return ast_.add_function(AstFunction{
      .name = name.text,
      .parameters = std::move(parameters),
      .return_type = std::move(return_type),
      .body = std::move(body),
      .span = {start.span.start, end},
      .attributes = std::move(attributes),
  });
}

AstNamedType Parser::parse_type() {
  const Token name = expect(TokenKind::Identifier, "expected type");

  return AstNamedType{
      .name = name.text,
      .span = name.span,
  };
}

std::vector<AstParameter> Parser::parse_parameters() {
  std::vector<AstParameter> parameters;

  if (at(TokenKind::RParen)) {
    return parameters;
  }

  while (true) {
    const Token name = expect(TokenKind::Identifier, "expected parameter name");

    expect(TokenKind::Colon, "expected `:` after parameter name");

    AstNamedType type = parse_type();

    parameters.push_back(AstParameter{
        .name = name.text,
        .type = std::move(type),
        .span = {name.span.start, type.span.end},
    });

    if (!at(TokenKind::Comma)) {
      break;
    }

    advance();

    // trailing comma 허용
    if (at(TokenKind::RParen)) {
      break;
    }
  }

  return parameters;
}

AstStmtId Parser::parse_statement() {
  if (at(TokenKind::If)) {
    return parse_if();
  }
  if (at(TokenKind::Return)) {
    return parse_return();
  }

  if (at(TokenKind::Identifier) && at(TokenKind::Colon, 1)) {
    return parse_variable();
  } else if (at(TokenKind::Identifier)) {
    const auto start = current().span.start;
    const auto value = parse_expression();
    const auto newline =
        expect(TokenKind::Newline, "expected a new line after expression");

    return ast_.add_stmt(
        AstStmt{.kind = AstExprStmt{value}, .span = {start, newline.span.end}});
  }

  throw DiagnosticError(DiagnosticKind::Parse, "expected statement",
                        current().span);
}

std::vector<AstStmtId> Parser::parse_block() {
  expect(TokenKind::Newline, "expected newline after block header");
  expect(TokenKind::Indent, "expected indented block body");
  std::vector<AstStmtId> body;
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    body.push_back(parse_statement());
  }
  expect(TokenKind::Dedent, "expected end of block body");
  return body;
}

AstStmtId Parser::parse_if() {
  const auto start = expect(TokenKind::If, "expected `if`");
  const auto condition = parse_expression();
  expect(TokenKind::Colon, "expected `:` after condition");
  auto yes = parse_block();
  std::vector<AstStmtId> no;
  if (at(TokenKind::Else)) {
    advance();
    expect(TokenKind::Colon, "expected `:` after `else`");
    no = parse_block();
  }
  const auto end = tokens_.at(position_ - 1).span.end;
  return ast_.add_stmt({AstIfStmt{condition, std::move(yes), std::move(no)},
                        {start.span.start, end}});
}

AstStmtId Parser::parse_variable() {
  const Token name = expect(TokenKind::Identifier, "expected variable name");

  expect(TokenKind::Colon, "expected `:` after variable name");

  AstNamedType type = parse_type();

  expect(TokenKind::Equal, "expected `=` in variable declaration");

  const AstExprId initializer = parse_expression();

  const Token newline =
      expect(TokenKind::Newline, "expected newline after variable declaration");

  return ast_.add_stmt(AstStmt{
      .kind =
          AstVariableStmt{
              .name = name.text,
              .type = std::move(type),
              .initializer = initializer,
          },
      .span = {name.span.start, newline.span.end},
  });
}

AstStmtId Parser::parse_return() {
  const Token start = expect(TokenKind::Return, "expected `return`");
  std::optional<AstExprId> value;
  if (!at(TokenKind::Newline)) {
    value = parse_expression();
  }
  const Token newline =
      expect(TokenKind::Newline, "expected newline after return");

  return ast_.add_stmt(AstStmt{
      .kind =
          AstReturnStmt{
              .value = value,
          },
      .span = {start.span.start, newline.span.end},
  });
}

AstExprId Parser::parse_expression() { return parse_comparison(); }

AstExprId Parser::parse_primary() {
  const Token token = advance();
  if (token.kind == TokenKind::Integer || token.kind == TokenKind::Minus) {
    std::string text = token.text;
    Span span = token.span;
    if (token.kind == TokenKind::Minus) {
      const auto integer =
          expect(TokenKind::Integer,
                 "only negative integer literals are supported here");
      text += integer.text;
      span.end = integer.span.end;
    }
    std::int64_t value{};
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
      throw DiagnosticError(
          DiagnosticKind::Parse,
          "integer literal exceeds supported signed 64-bit range", span);
    }
    return ast_.add_expr({AstIntegerExpr{value}, span});
  }
  if (token.kind == TokenKind::String) {
    if (token.text.size() < 2 || token.text.front() != '"' ||
        token.text.back() != '"') {
      throw DiagnosticError(DiagnosticKind::Parse,
                            "invalid string literal token", token.span);
    }
    std::string value;
    for (std::size_t i = 1; i < token.text.size() - 1; ++i) {
      const char c = token.text[i];
      if (c != '\\') {
        value.push_back(c);
        continue;
      }
      const auto escape_start = i;
      if (++i >= token.text.size() - 1) {
        throw DiagnosticError(DiagnosticKind::Parse, "incomplete string escape",
                              token.span);
      }
      switch (token.text[i]) {
      case '0':
        value.push_back('\0');
        break;
      case '"':
        value.push_back('"');
        break;
      case '\\':
        value.push_back('\\');
        break;
      case 'n':
        value.push_back('\n');
        break;
      case 'r':
        value.push_back('\r');
        break;
      case 't':
        value.push_back('\t');
        break;
      default:
        throw DiagnosticError(
            DiagnosticKind::Parse, "unsupported string escape",
            {token.span.start + escape_start, token.span.start + i + 1});
      }
    }
    return ast_.add_expr({AstStringExpr{std::move(value)}, token.span});
  }
  if (token.kind == TokenKind::True || token.kind == TokenKind::False) {
    return ast_.add_expr(
        {AstBoolExpr{token.kind == TokenKind::True}, token.span});
  }
  if (token.kind == TokenKind::Identifier) {
    return ast_.add_expr({AstNameExpr{token.text}, token.span});
  }
  if (token.kind == TokenKind::LParen) {
    const auto expression = parse_expression();
    expect(TokenKind::RParen, "expected `)` after expression");
    return expression;
  }
  throw DiagnosticError(DiagnosticKind::Parse, "expected expression",
                        token.span);
}

AstExprId Parser::parse_comparison() {
  AstExprId lhs = parse_additive();

  if (!at(TokenKind::Less) && !at(TokenKind::Greater) &&
      !at(TokenKind::EqualEqual)) {
    return lhs;
  }

  const Token op = advance();

  const AstExprId rhs = parse_additive();

  BinaryOp binary_op;

  switch (op.kind) {
  case TokenKind::Less:
    binary_op = BinaryOp::Less;
    break;

  case TokenKind::Greater:
    binary_op = BinaryOp::Greater;
    break;

  case TokenKind::EqualEqual:
    binary_op = BinaryOp::Equal;
    break;

  default:
    throw DiagnosticError(DiagnosticKind::Internal,
                          "invalid comparison operator", op.span);
  }

  const Span span{ast_.expr(lhs).span.start, ast_.expr(rhs).span.end};

  const AstExprId result = ast_.add_expr(AstExpr{
      .kind =
          AstBinaryExpr{
              .op = binary_op,
              .lhs = lhs,
              .rhs = rhs,
          },
      .span = span,
  });

  if (at(TokenKind::Less) || at(TokenKind::Greater) ||
      at(TokenKind::EqualEqual)) {
    throw DiagnosticError(DiagnosticKind::Parse,
                          "chained comparisons are not implemented yet",
                          current().span);
  }

  return result;
}

AstExprId Parser::parse_additive() {
  AstExprId lhs = parse_multiplicative();

  while (at(TokenKind::Plus) || at(TokenKind::Minus)) {
    const Token op = advance();

    const AstExprId rhs = parse_multiplicative();

    const BinaryOp binary_op =
        op.kind == TokenKind::Plus ? BinaryOp::Add : BinaryOp::Subtract;

    lhs = ast_.add_expr(AstExpr{
        .kind =
            AstBinaryExpr{
                .op = binary_op,
                .lhs = lhs,
                .rhs = rhs,
            },
        .span = {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end},
    });
  }

  return lhs;
}

AstExprId Parser::parse_multiplicative() {
  AstExprId lhs = parse_postfix();

  while (at(TokenKind::Star) || at(TokenKind::Slash)) {
    const Token op = advance();

    const AstExprId rhs = parse_postfix();

    const BinaryOp binary_op =
        op.kind == TokenKind::Star ? BinaryOp::Multiply : BinaryOp::Divide;

    lhs = ast_.add_expr(AstExpr{
        .kind =
            AstBinaryExpr{
                .op = binary_op,
                .lhs = lhs,
                .rhs = rhs,
            },
        .span = {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end},
    });
  }

  return lhs;
}

AstExprId Parser::parse_postfix() {
  AstExprId expression = parse_primary();

  while (at(TokenKind::LParen)) {
    advance();

    std::vector<AstExprId> arguments = parse_arguments();

    const Token close =
        expect(TokenKind::RParen, "expected `)` after arguments");

    expression = ast_.add_expr(AstExpr{
        .kind =
            AstCallExpr{
                .callee = expression,
                .arguments = std::move(arguments),
            },
        .span = {ast_.expr(expression).span.start, close.span.end},
    });
  }

  return expression;
}

std::vector<AstExprId> Parser::parse_arguments() {
  std::vector<AstExprId> arguments;

  if (at(TokenKind::RParen)) {
    return arguments;
  }

  while (true) {
    arguments.push_back(parse_expression());

    if (!at(TokenKind::Comma)) {
      break;
    }

    advance();

    if (at(TokenKind::RParen)) {
      break;
    }
  }

  return arguments;
}
} // namespace taipan
