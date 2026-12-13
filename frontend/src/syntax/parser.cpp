#include "taipan/syntax/parser.hpp"
#include "taipan/support/utf8.h"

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
    auto attributes = parse_attributes();
    if (at(TokenKind::Import) || at(TokenKind::From)) {
      if (!attributes.empty()) throw DiagnosticError(DiagnosticKind::Parse, "import does not accept attributes", attributes.front().span);
      if (at(TokenKind::Import) && at(TokenKind::Identifier, 1) && at(TokenKind::String, 2)) parse_import();
      else parse_module_import();
    }
    else if (at(TokenKind::Comptime)) {
      if (!attributes.empty()) throw DiagnosticError(DiagnosticKind::Parse, "comptime does not accept attributes", attributes.front().span);
      ast_.comptime.push_back(parse_comptime());
    }
    else if (at(TokenKind::Struct)) parse_struct(std::move(attributes));
    else if (at(TokenKind::Proto)) parse_proto(std::move(attributes));
    else if (at(TokenKind::Enum)) parse_enum(std::move(attributes));
    else (void)parse_function(std::move(attributes));
  }

  return std::move(ast_);
}

void Parser::parse_module_import() {
  const auto start = advance();
  auto qualified = [&] {
    auto name = expect(TokenKind::Identifier, "expected module name").text;
    while (at(TokenKind::Dot)) { advance(); name += "." + expect(TokenKind::Identifier, "expected module path component").text; }
    return name;
  };
  if (start.kind == TokenKind::From) {
    auto module = qualified();
    expect(TokenKind::Import, "expected import after module name");
    const bool grouped = at(TokenKind::LParen);
    if (grouped) advance();
    std::vector<AstImportName> names;
    do {
      const auto name = expect(TokenKind::Identifier, "expected imported name; wildcard and relative imports are not yet supported");
      auto alias = name.text;
      if (at(TokenKind::As)) { advance(); alias = expect(TokenKind::Identifier, "expected import alias").text; }
      names.push_back({name.text, std::move(alias), {name.span.start, tokens_[position_ - 1].span.end}});
      if (!at(TokenKind::Comma)) break;
      advance();
      if (grouped && at(TokenKind::RParen)) break;
    } while (true);
    if (grouped) expect(TokenKind::RParen, "expected `)` after imported names");
    const auto end = expect(TokenKind::Newline, "expected newline after import");
    ast_.module_imports.push_back({std::move(module), {}, std::move(names), {start.span.start, end.span.end}});
  } else {
    std::vector<AstModuleImport> imports;
    do {
      auto name = qualified();
      std::string alias;
      if (at(TokenKind::As)) { advance(); alias = expect(TokenKind::Identifier, "expected import alias").text; }
      imports.push_back({std::move(name), std::move(alias), {}, {start.span.start, tokens_[position_ - 1].span.end}});
      if (!at(TokenKind::Comma)) break;
      advance();
    } while (true);
    const auto end = expect(TokenKind::Newline, "expected newline after import");
    for (auto& item : imports) { item.span.end = end.span.end; ast_.module_imports.push_back(std::move(item)); }
  }
}

void Parser::parse_import() {
  const auto start = advance();
  const auto language = expect(TokenKind::Identifier, "expected c or cpp after import");
  if (language.text != "c" && language.text != "cpp")
    throw DiagnosticError(DiagnosticKind::Parse, "foreign import requires c or cpp", language.span);
  const auto header = expect(TokenKind::String, "expected header string");
  // Use the existing string decoder, including its escape diagnostics.
  --position_;
  const auto decoded = parse_primary();
  expect(TokenKind::As, "expected as after header");
  const auto alias = expect(TokenKind::Identifier, "expected import alias");
  const auto end = expect(TokenKind::Newline, "expected newline after import");
  ast_.imports.push_back({language.text, std::get<AstStringExpr>(ast_.expr(decoded).kind).value,
                         alias.text, {start.span.start, end.span.end}});
}

std::vector<AstAttribute> Parser::parse_attributes() {
  std::vector<AstAttribute> attributes;
  while (at(TokenKind::At)) {
    const auto start = advance();
    const auto name = expect(TokenKind::Identifier, "expected attribute name");
    std::vector<AstExprId> arguments;
    if (at(TokenKind::LParen)) {
      advance();
      while (!at(TokenKind::RParen)) {
        attribute_argument_ = true;
        arguments.push_back(parse_expression());
        attribute_argument_ = false;
        if (!at(TokenKind::Comma))
          break;
        advance();
      }
      expect(TokenKind::RParen, "expected `)` after attribute arguments");
    }
    if (at(TokenKind::LBracket))
      throw DiagnosticError(DiagnosticKind::Parse,
                            "attribute arguments use parentheses", current().span);
    const auto end =
        expect(TokenKind::Newline, "expected newline after attribute");
    attributes.push_back(
        {name.text, std::move(arguments), {start.span.start, end.span.end}});
  }
  return attributes;
}

AstFunction Parser::parse_signature(bool member) {
  const Token start = expect(TokenKind::Def, "expected `def`");

  const Token name = expect(TokenKind::Identifier, "expected function name");
  auto generics = parse_generics();

  expect(TokenKind::LParen, "expected `(`");

  std::vector<AstParameter> parameters = parse_parameters(member);

  expect(TokenKind::RParen, "expected `)`");

  expect(TokenKind::Arrow, "expected `->`");

  AstNamedType return_type = parse_type();
  return AstFunction{name.text, std::move(parameters), std::move(return_type), {},
                     {start.span.start, tokens_.at(position_ - 1).span.end}, {}, {}, std::move(generics)};
}

AstFunctionId Parser::parse_function(std::vector<AstAttribute> attributes,
                                    std::optional<AstStructId> owner) {
  auto function = parse_signature(owner.has_value());
  const auto outer_values = value_names_;
  for (const auto& parameter : function.parameters) value_names_.insert(parameter.name);
  bool external = false;
  for (const auto& attribute : attributes) if (attribute.name == "extern") external = true;
  if (external) {
    expect(TokenKind::Newline, "external declarations have a signature and no body");
    function.foreign = AstForeignFunction{function.name, false, {}};
  } else {
    expect(TokenKind::Colon, "expected `:`");
    function.body = parse_block();
  }
  function.span.end = tokens_.at(position_ - 1).span.end;
  function.attributes = std::move(attributes);
  function.owner = owner;
  value_names_ = outer_values;
  return ast_.add_function(std::move(function));
}

void Parser::parse_struct(std::vector<AstAttribute> attributes) {
  const auto start = expect(TokenKind::Struct, "expected `struct`");
  const auto name = expect(TokenKind::Identifier, "expected struct name");
  auto generics = parse_generics();
  expect(TokenKind::Colon, "expected `:` after struct name");
  expect(TokenKind::Newline, "expected newline after struct header");
  expect(TokenKind::Indent, "expected indented struct body");
  AstStruct declaration{name.text, {}, {}, std::move(attributes), {start.span.start, start.span.end}};
  declaration.generics = std::move(generics);
  const AstStructId owner{static_cast<std::uint32_t>(ast_.structures().size())};
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    auto member_attributes = parse_attributes();
    if (at(TokenKind::Def)) declaration.methods.push_back(parse_function(std::move(member_attributes), owner));
    else {
      if (!member_attributes.empty())
        throw DiagnosticError(DiagnosticKind::Parse, "field attributes are not implemented", current().span);
      const auto field = expect(TokenKind::Identifier, "expected field or method declaration");
      expect(TokenKind::Colon, "expected `:` after field name");
      auto type = parse_type();
      const auto end = expect(TokenKind::Newline, "expected newline after field type");
      declaration.fields.push_back({field.text, std::move(type), {field.span.start, end.span.end}});
    }
  }
  declaration.span.end = expect(TokenKind::Dedent, "expected end of struct body").span.end;
  (void)ast_.add_struct(std::move(declaration));
}

void Parser::parse_proto(std::vector<AstAttribute> attributes) {
  const auto start = expect(TokenKind::Proto, "expected `proto`");
  const auto name = expect(TokenKind::Identifier, "expected proto name");
  auto generics = parse_generics();
  expect(TokenKind::Colon, "expected `:` after proto name");
  expect(TokenKind::Newline, "expected newline after proto header");
  expect(TokenKind::Indent, "expected indented proto body");
  AstProto declaration{name.text, {}, std::move(attributes), {start.span.start, start.span.end}};
  declaration.generics = std::move(generics);
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    if (!at(TokenKind::Def))
      throw DiagnosticError(DiagnosticKind::Parse, "proto currently accepts method/function signatures only", current().span);
    auto requirement = parse_signature(true);
    requirement.span.end = expect(TokenKind::Newline, "expected newline after proto signature; default implementations are not implemented").span.end;
    declaration.requirements.push_back(std::move(requirement));
  }
  declaration.span.end = expect(TokenKind::Dedent, "expected end of proto body").span.end;
  (void)ast_.add_proto(std::move(declaration));
}

// Skip nested arguments without creating speculative expression nodes. The
// token after a bracket also distinguishes a type application from indexing.
static std::size_t after_brackets(const std::vector<Token>& tokens, std::size_t start) {
  unsigned depth = 0;
  for (auto i = start; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::LBracket) ++depth;
    if (tokens[i].kind == TokenKind::RBracket && --depth == 0) return i + 1;
  }
  throw DiagnosticError(DiagnosticKind::Parse, "expected `]`", tokens[start].span);
}

AstNamedType Parser::parse_generic_argument() {
  // A bare identifier can denote a type or a compile-time value. Keep its
  // name until the declaration is known. Parse arithmetic and calls normally.
  if (at(TokenKind::Identifier) || at(TokenKind::Auto) || at(TokenKind::None)) {
    std::size_t next = 1;
    while (at(TokenKind::Dot, next) && at(TokenKind::Identifier, next + 1)) next += 2;
    if (at(TokenKind::LBracket, next)) next = after_brackets(tokens_, position_ + next) - position_;
    while (at(TokenKind::Star, next)) ++next;
    if ((at(TokenKind::Comma, next) || at(TokenKind::RBracket, next)) &&
        (next == 1 || !value_names_.contains(current().text)))
      return parse_type();
  }
  const auto id = parse_expression();
  AstNamedType result{"", ast_.expr(id).span};
  ast_.has_comptime = true;
  result.value_expr = id;
  return result;
}

AstNamedType Parser::parse_type() {
  const Token name = at(TokenKind::Auto) || at(TokenKind::None) ? advance()
      : expect(TokenKind::Identifier, "expected type");
  AstNamedType result{name.text, name.span};
  while (at(TokenKind::Dot)) {
    advance();
    const auto member = expect(TokenKind::Identifier, "expected qualified type name");
    result.name += "." + member.text;
    result.span.end = member.span.end;
  }
  if (at(TokenKind::LBracket)) {
    advance();
    if (result.name == "Array") {
      result.arguments.push_back(parse_type());
      expect(TokenKind::Comma, "Array requires an element type and length");
      if (at(TokenKind::Integer) && at(TokenKind::RBracket, 1)) {
        const auto length = advance();
        std::uint64_t count{};
        const auto parsed = std::from_chars(length.text.data(), length.text.data() + length.text.size(), count);
        if (parsed.ec != std::errc{} || count > INT64_MAX)
          throw DiagnosticError(DiagnosticKind::Parse, "array length exceeds the supported i64 length range", length.span);
        result.array_length = count;
      } else {
        ast_.has_comptime = true;
        result.value_expr = parse_expression();
      }
    } else {
      result.arguments.push_back(parse_generic_argument());
      while (at(TokenKind::Comma)) { advance(); result.arguments.push_back(parse_generic_argument()); }
    }
    result.span.end = expect(TokenKind::RBracket, "expected `]` after type arguments").span.end;
  }
  while (at(TokenKind::Star)) { result.span.end = advance().span.end; ++result.pointers; }
  return result;
}

std::vector<AstGenericParameter> Parser::parse_generics() {
  std::vector<AstGenericParameter> result;
  if (!at(TokenKind::LBracket)) return result;
  advance();
  do {
    const bool comptime = at(TokenKind::Comptime);
    if (comptime) { ast_.has_comptime = true; advance(); }
    const auto name = expect(TokenKind::Identifier, "expected generic parameter name");
    std::optional<AstNamedType> bound;
    if (at(TokenKind::Colon)) { advance(); bound = parse_type(); }
    else if (comptime) throw DiagnosticError(DiagnosticKind::Parse, "comptime parameter requires a type", name.span);
    result.push_back({name.text, std::move(bound), name.span, comptime});
    if (!at(TokenKind::Comma)) break;
    advance();
  } while (!at(TokenKind::RBracket));
  expect(TokenKind::RBracket, "expected `]` after type parameters");
  return result;
}

void Parser::parse_enum(std::vector<AstAttribute> attributes) {
  const auto start = expect(TokenKind::Enum, "expected enum");
  if (!attributes.empty()) throw DiagnosticError(DiagnosticKind::Parse, "enum attributes are not yet supported", attributes.front().span);
  const auto name = expect(TokenKind::Identifier, "expected enum name");
  auto generics = parse_generics();
  expect(TokenKind::Colon, "expected `:` after enum name");
  expect(TokenKind::Newline, "expected newline after enum header");
  expect(TokenKind::Indent, "expected enum variants");
  AstEnum result{name.text, {}, start.span};
  result.generics = std::move(generics);
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    const auto variant = expect(TokenKind::Identifier, "expected enum variant");
    AstEnumVariant item{variant.text, {}, variant.span};
    if (at(TokenKind::LParen)) {
      advance();
      while (!at(TokenKind::RParen)) {
        const auto field = expect(TokenKind::Identifier, "expected variant field name");
        expect(TokenKind::Colon, "expected `:` after variant field name");
        auto type = parse_type();
        item.fields.push_back({field.text, type, {field.span.start, type.span.end}});
        if (!at(TokenKind::Comma)) break;
        advance();
      }
      expect(TokenKind::RParen, "expected `)` after variant fields");
    }
    item.span.end = expect(TokenKind::Newline, "expected newline after variant").span.end;
    result.variants.push_back(std::move(item));
  }
  result.span.end = expect(TokenKind::Dedent, "expected end of enum body").span.end;
  (void)ast_.add_enum(std::move(result));
}

AstStmtId Parser::parse_match() {
  const auto start = expect(TokenKind::Match, "expected match");
  const auto value = parse_expression();
  expect(TokenKind::Colon, "expected `:` after match value");
  expect(TokenKind::Newline, "expected newline after match");
  expect(TokenKind::Indent, "expected indented cases");
  std::vector<AstMatchArm> arms;
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    const auto begin = expect(TokenKind::Case, "expected case");
    AstPattern pattern{AstPattern::Kind::Binding, {}, {}, {}, false, current().span};
    if (at(TokenKind::None)) { advance(); pattern.kind = AstPattern::Kind::None; }
    else if (at(TokenKind::True) || at(TokenKind::False)) {
      pattern.boolean = advance().kind == TokenKind::True;
      pattern.kind = AstPattern::Kind::Boolean;
    } else {
      const auto name = expect(TokenKind::Identifier, "expected enum variant, None, bool or binding pattern");
      pattern.name = name.text;
      if (at(TokenKind::Dot)) {
        advance();
        pattern.kind = AstPattern::Kind::Variant;
        pattern.owner = pattern.name;
        pattern.name = expect(TokenKind::Identifier, "expected variant name").text;
        while (at(TokenKind::Dot)) {
          advance(); pattern.owner += "." + pattern.name;
          pattern.name = expect(TokenKind::Identifier, "expected variant name").text;
        }
        if (at(TokenKind::LParen)) {
          advance();
          while (!at(TokenKind::RParen)) {
            pattern.fields.push_back(expect(TokenKind::Identifier, "variant payload patterns require bindings or `_`").text);
            if (!at(TokenKind::Comma)) break;
            advance();
          }
          expect(TokenKind::RParen, "expected `)` after payload bindings");
        }
      }
    }
    pattern.span.end = current().span.start;
    expect(TokenKind::Colon, "expected `:` after pattern; guards and nested patterns are not yet supported");
    const auto outer_values = value_names_;
    if (pattern.kind == AstPattern::Kind::Binding) value_names_.insert(pattern.name);
    for (const auto& field : pattern.fields) value_names_.insert(field);
    auto body = parse_block();
    value_names_ = outer_values;
    const auto end = ast_.stmt(body.back()).span.end;
    arms.push_back({std::move(pattern), std::move(body), {begin.span.start, end}});
  }
  const auto end = expect(TokenKind::Dedent, "expected end of match");
  return ast_.add_stmt({AstMatchStmt{value, std::move(arms)}, {start.span.start, end.span.end}});
}

std::vector<AstParameter> Parser::parse_parameters(bool member) {
  std::vector<AstParameter> parameters;

  if (at(TokenKind::RParen)) {
    return parameters;
  }

  while (true) {
    const Token name = expect(TokenKind::Identifier, "expected parameter name");

    AstNamedType type;
    if (member && parameters.empty() && name.text == "self" && !at(TokenKind::Colon))
      type = {"Self", name.span};
    else {
      expect(TokenKind::Colon, "expected `:` after parameter name");
      type = parse_type();
    }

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

AstStmtId Parser::parse_comptime() {
  ast_.has_comptime = true;
  const auto start = expect(TokenKind::Comptime, "expected `comptime`");
  if (at(TokenKind::Colon)) {
    advance();
    auto body = parse_block();
    return ast_.add_stmt({AstComptimeStmt{std::move(body)}, {start.span.start, tokens_.at(position_ - 1).span.end}});
  }
  if (!at(TokenKind::Identifier))
    throw DiagnosticError(DiagnosticKind::Parse, "expected a binding or `:` after comptime", current().span);
  const auto id = parse_variable();
  auto& variable = ast_.edit_stmt(id);
  std::get<AstVariableStmt>(variable.kind).comptime = true;
  variable.span.start = start.span.start;
  return id;
}

AstStmtId Parser::parse_statement() {
  if (at(TokenKind::Comptime)) return parse_comptime();
  // Keep `with` available as a local or function name outside a block header.
  if (at(TokenKind::Identifier) && current().text == "with") {
    std::size_t next = 1;
    while (!at(TokenKind::As, next) && !at(TokenKind::Newline, next) && !at(TokenKind::Eof, next)) ++next;
    if (at(TokenKind::Identifier, 1) || at(TokenKind::As, next)) {
      const auto start = advance();
      const auto context = parse_expression();
      expect(TokenKind::As, "expected `as` after with expression");
      const auto name = expect(TokenKind::Identifier, "expected binding after `as`");
      expect(TokenKind::Colon, "expected `:` after with binding");
      const bool inserted = value_names_.insert(name.text).second;
      auto body = parse_block();
      if (inserted) value_names_.erase(name.text);
      return ast_.add_stmt({AstWithStmt{context, name.text, std::move(body)},
                            {start.span.start, tokens_.at(position_ - 1).span.end}});
    }
  }
  if (at(TokenKind::Unsafe)) {
    const auto start = advance();
    expect(TokenKind::Colon, "expected `:` after unsafe");
    auto body = parse_block();
    return ast_.add_stmt({AstUnsafeStmt{std::move(body)}, {start.span.start, tokens_.at(position_ - 1).span.end}});
  }
  if (at(TokenKind::If)) {
    return parse_if();
  }
  if (at(TokenKind::While)) {
    return parse_while();
  }
  if (at(TokenKind::For)) return parse_for();
  if (at(TokenKind::Match)) return parse_match();
  if (at(TokenKind::Break) || at(TokenKind::Continue)) {
    const auto start = advance();
    const auto end = expect(TokenKind::Newline, "expected newline after loop control");
    AstStmtKind kind = start.kind == TokenKind::Break
                          ? AstStmtKind{AstBreakStmt{}} : AstStmtKind{AstContinueStmt{}};
    return ast_.add_stmt({std::move(kind), {start.span.start, end.span.end}});
  }
  if (at(TokenKind::Return)) {
    return parse_return();
  }

  if (at(TokenKind::Identifier) && at(TokenKind::Colon, 1)) {
    return parse_variable();
  } else if (at(TokenKind::Identifier) && at(TokenKind::Equal, 1)) {
    return parse_assignment();
  } else if (at(TokenKind::Identifier) || at(TokenKind::String) || at(TokenKind::LParen)
             || at(TokenKind::Star) || at(TokenKind::Ampersand) || at(TokenKind::LBracket) || at(TokenKind::Try)) {
    const auto start = current().span.start;
    const auto value = parse_expression();
    if (at(TokenKind::Equal)) {
      if (const auto* pointer = std::get_if<AstDereferenceExpr>(&ast_.expr(value).kind)) {
        const auto target = pointer->operand;
        advance();
        const auto assigned = parse_expression();
        const auto newline = expect(TokenKind::Newline, "expected newline after pointer store");
        return ast_.add_stmt({AstPointerAssignStmt{target, assigned}, {start, newline.span.end}});
      }
      if (!std::holds_alternative<AstMemberExpr>(ast_.expr(value).kind) && !std::holds_alternative<AstIndexExpr>(ast_.expr(value).kind))
        throw DiagnosticError(DiagnosticKind::Parse, "invalid assignment target", ast_.expr(value).span);
      expect(TokenKind::Equal, "expected assignment");
      const auto assigned = parse_expression();
      const auto newline = expect(TokenKind::Newline, "expected newline after field assignment");
      return ast_.add_stmt({AstFieldAssignStmt{value, assigned}, {start, newline.span.end}});
    }
    const auto newline =
        expect(TokenKind::Newline, "expected a new line after expression");

    return ast_.add_stmt(
        AstStmt{.kind = AstExprStmt{value}, .span = {start, newline.span.end}});
  }

  throw DiagnosticError(DiagnosticKind::Parse, "expected statement",
                        current().span);
}

std::vector<AstStmtId> Parser::parse_block() {
  const auto outer_values = value_names_;
  expect(TokenKind::Newline, "expected newline after block header");
  expect(TokenKind::Indent, "expected indented block body");
  std::vector<AstStmtId> body;
  while (!at(TokenKind::Dedent) && !at(TokenKind::Eof)) {
    body.push_back(parse_statement());
  }
  expect(TokenKind::Dedent, "expected end of block body");
  value_names_ = outer_values;
  return body;
}

AstStmtId Parser::parse_if() {
  return parse_conditional(TokenKind::If);
}

AstStmtId Parser::parse_while() {
  const auto start = expect(TokenKind::While, "expected `while`");
  const auto condition = parse_expression();
  expect(TokenKind::Colon, "expected `:` after while condition");
  auto body = parse_block();
  auto otherwise = parse_loop_else();
  const auto end = tokens_.at(position_ - 1).span.end;
  return ast_.add_stmt({AstWhileStmt{condition, std::move(body), std::move(otherwise)},
                       {start.span.start, end}});
}

std::vector<AstStmtId> Parser::parse_loop_else() {
  if (!at(TokenKind::Else)) return {};
  advance();
  expect(TokenKind::Colon, "expected `:` after `else`");
  return parse_block();
}

AstStmtId Parser::parse_for() {
  const auto start = expect(TokenKind::For, "expected `for`");
  const auto name = expect(TokenKind::Identifier, "expected for loop variable");
  expect(TokenKind::In, "expected `in` after for loop variable");
  const auto iterable = parse_expression();
  expect(TokenKind::Colon, "expected `:` after for iterable");
  value_names_.insert(name.text);
  auto body = parse_block();
  auto otherwise = parse_loop_else();
  const auto end = tokens_.at(position_ - 1).span.end;
  return ast_.add_stmt({AstForStmt{name.text, iterable, std::move(body), std::move(otherwise)},
                       {start.span.start, end}});
}

AstStmtId Parser::parse_conditional(TokenKind keyword) {
  const auto start = expect(keyword, "expected conditional branch");
  const auto condition = parse_expression();
  expect(TokenKind::Colon, "expected `:` after condition");
  auto yes = parse_block();
  std::vector<AstStmtId> no;
  if (at(TokenKind::Elif)) {
    no.push_back(parse_conditional(TokenKind::Elif));
  } else if (at(TokenKind::Else)) {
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
  value_names_.insert(name.text);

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

AstStmtId Parser::parse_assignment() {
  const auto name = expect(TokenKind::Identifier, "expected assignment target");
  expect(TokenKind::Equal, "expected `=` after assignment target");
  const auto value = parse_expression();
  const auto newline =
      expect(TokenKind::Newline, "expected newline after assignment");
  return ast_.add_stmt({AstAssignStmt{name.text, value},
                        {name.span.start, newline.span.end}});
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

AstExprId Parser::parse_expression() {
  if (!at(TokenKind::Lambda)) return parse_or();

  const auto start = advance().span.start;
  const auto outer = value_names_;
  std::vector<AstLambdaParameter> parameters;
  while (!at(TokenKind::Colon)) {
    const auto name = expect(TokenKind::Identifier, "expected lambda parameter");
    parameters.push_back({name.text, name.span});
    value_names_.insert(name.text);
    if (!at(TokenKind::Comma)) break;
    advance();
  }
  expect(TokenKind::Colon, "expected ':' before lambda expression");
  const auto body = parse_expression();
  value_names_ = outer;
  return ast_.add_expr({AstLambdaExpr{std::move(parameters), body},
                        {start, ast_.expr(body).span.end}});
}

AstExprId Parser::parse_or() {
  auto lhs = parse_and();
  while (at(TokenKind::Or)) {
    advance();
    const auto rhs = parse_and();
    lhs = ast_.add_expr({AstBinaryExpr{BinaryOp::Or, lhs, rhs},
                        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
}

AstExprId Parser::parse_and() {
  auto lhs = parse_not();
  while (at(TokenKind::And)) {
    advance();
    const auto rhs = parse_not();
    lhs = ast_.add_expr({AstBinaryExpr{BinaryOp::And, lhs, rhs},
                        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
}

AstExprId Parser::parse_not() {
  if (!at(TokenKind::Not)) return parse_comparison();
  const auto start = advance();
  const auto operand = parse_not();
  return ast_.add_expr({AstNotExpr{operand},
                       {start.span.start, ast_.expr(operand).span.end}});
}

AstExprId Parser::parse_primary() {
  const Token token = advance();
  if (token.kind == TokenKind::LBracket) {
    std::vector<AstExprId> elements;
    while (!at(TokenKind::RBracket)) {
      elements.push_back(parse_expression());
      if (!at(TokenKind::Comma)) break;
      advance();
    }
    const auto end = expect(TokenKind::RBracket, "expected `]` after array literal");
    return ast_.add_expr({AstArrayExpr{std::move(elements)}, {token.span.start, end.span.end}});
  }
  if (token.kind == TokenKind::None) return ast_.add_expr({AstNoneExpr{}, token.span});
  if (token.kind == TokenKind::Float)
    return ast_.add_expr({AstFloatExpr{token.text}, token.span});
  if (token.kind == TokenKind::Minus && !at(TokenKind::Integer)) {
    if (at(TokenKind::Float)) {
      const auto value = advance();
      return ast_.add_expr({AstFloatExpr{"-" + value.text}, {token.span.start, value.span.end}});
    }
    const auto operand = parse_postfix();
    return ast_.add_expr({AstNegateExpr{operand}, {token.span.start, ast_.expr(operand).span.end}});
  }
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
    return ast_.add_expr({AstIntegerExpr{std::move(text)}, span});
  }
  if (token.kind == TokenKind::String || token.kind == TokenKind::Char) {
    const char quote = token.kind == TokenKind::Char ? '\'' : '"';
    if (token.text.size() < 2 || token.text.front() != quote ||
        token.text.back() != quote) {
      throw DiagnosticError(DiagnosticKind::Parse,
                            quote == '\'' ? "invalid char literal token" : "invalid string literal token", token.span);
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
        throw DiagnosticError(DiagnosticKind::Parse, quote == '\'' ? "incomplete char escape" : "incomplete string escape",
                              token.span);
      }
      switch (token.text[i]) {
      case '\'':
        if (token.kind != TokenKind::Char)
          throw DiagnosticError(DiagnosticKind::Parse, "unsupported string escape", token.span);
        value.push_back('\'');
        break;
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
            DiagnosticKind::Parse, quote == '\'' ? "unsupported char escape" : "unsupported string escape",
            {token.span.start + escape_start, token.span.start + i + 1});
      }
    }
    if (token.kind == TokenKind::Char) {
      std::size_t offset = 0;
      std::uint32_t point = 0;
      if (!taipan_utf8_next(value.data(), value.size(), &offset, &point) || offset != value.size())
        throw DiagnosticError(DiagnosticKind::Parse, "char literal requires exactly one Unicode scalar value", token.span);
      return ast_.add_expr({AstCharExpr{point}, token.span});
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
  AstExprId lhs = parse_bit_or();

  if (at(TokenKind::Is)) {
    advance();
    bool negated = false;
    if (at(TokenKind::Not)) { advance(); negated = true; }
    const auto end = expect(TokenKind::None, "identity comparison currently requires None");
    if (is_comparison(current().kind) || at(TokenKind::Is))
      throw DiagnosticError(DiagnosticKind::Parse, "chained comparisons are not implemented yet", current().span);
    return ast_.add_expr({AstIsNoneExpr{lhs, negated}, {ast_.expr(lhs).span.start, end.span.end}});
  }

  if (!is_comparison(current().kind)) {
    return lhs;
  }

  const Token op = advance();

  const AstExprId rhs = parse_bit_or();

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

  case TokenKind::NotEqual:
    binary_op = BinaryOp::NotEqual;
    break;

  case TokenKind::LessEqual:
    binary_op = BinaryOp::LessEqual;
    break;

  case TokenKind::GreaterEqual:
    binary_op = BinaryOp::GreaterEqual;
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

  if (is_comparison(current().kind) || at(TokenKind::Is)) {
    throw DiagnosticError(DiagnosticKind::Parse,
                          "chained comparisons are not implemented yet",
                          current().span);
  }

  return result;
}

AstExprId Parser::parse_bit_or() {
  auto lhs = parse_bit_xor();
  while (at(TokenKind::Pipe)) {
    advance();
    const auto rhs = parse_bit_xor();
    lhs = ast_.add_expr({AstBinaryExpr{BinaryOp::BitOr, lhs, rhs},
        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
}

AstExprId Parser::parse_bit_xor() {
  auto lhs = parse_bit_and();
  while (at(TokenKind::Caret)) {
    advance();
    const auto rhs = parse_bit_and();
    lhs = ast_.add_expr({AstBinaryExpr{BinaryOp::BitXor, lhs, rhs},
        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
}

AstExprId Parser::parse_bit_and() {
  auto lhs = parse_shift();
  while (at(TokenKind::Ampersand)) {
    advance();
    const auto rhs = parse_shift();
    lhs = ast_.add_expr({AstBinaryExpr{BinaryOp::BitAnd, lhs, rhs},
        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
}

AstExprId Parser::parse_shift() {
  auto lhs = parse_additive();
  while (at(TokenKind::ShiftLeft) || at(TokenKind::ShiftRight)) {
    const auto op = advance();
    const auto rhs = parse_additive();
    lhs = ast_.add_expr({AstBinaryExpr{op.kind == TokenKind::ShiftLeft ? BinaryOp::ShiftLeft : BinaryOp::ShiftRight, lhs, rhs},
        {ast_.expr(lhs).span.start, ast_.expr(rhs).span.end}});
  }
  return lhs;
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
  AstExprId lhs = parse_unary();

  while (at(TokenKind::Star) || at(TokenKind::Slash) || at(TokenKind::FloorSlash) || at(TokenKind::Percent)) {
    const Token op = advance();

    const AstExprId rhs = parse_unary();

    const BinaryOp binary_op =
        op.kind == TokenKind::Star ? BinaryOp::Multiply : op.kind == TokenKind::Slash ? BinaryOp::Divide
        : op.kind == TokenKind::FloorSlash ? BinaryOp::FloorDivide : BinaryOp::Modulo;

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

AstExprId Parser::parse_unary() {
  if (at(TokenKind::Try)) {
    const auto start = advance().span.start;
    const auto operand = parse_unary();
    return ast_.add_expr({AstPropagateExpr{operand}, {start, ast_.expr(operand).span.end}});
  }
  if (at(TokenKind::Ampersand) || at(TokenKind::Star)) {
    const auto token = advance();
    const auto operand = parse_unary();
    const Span span{token.span.start, ast_.expr(operand).span.end};
    return token.kind == TokenKind::Ampersand ? ast_.add_expr({AstAddressExpr{operand}, span})
                                            : ast_.add_expr({AstDereferenceExpr{operand}, span});
  }
  if (at(TokenKind::Tilde) || (at(TokenKind::Minus) && !at(TokenKind::Integer, 1) && !at(TokenKind::Float, 1))) {
    const auto token = advance();
    const auto operand = parse_unary();
    const Span span{token.span.start, ast_.expr(operand).span.end};
    if (token.kind == TokenKind::Tilde) return ast_.add_expr({AstBitNotExpr{operand}, span});
    return ast_.add_expr({AstNegateExpr{operand}, span});
  }
  return parse_postfix();
}

bool Parser::type_application_base(AstExprId id) const {
  const auto& kind = ast_.expr(id).kind;
  if (const auto* name = std::get_if<AstNameExpr>(&kind)) return !value_names_.contains(name->name);
  if (const auto* member = std::get_if<AstMemberExpr>(&kind)) return type_application_base(member->object);
  return false;
}

AstExprId Parser::parse_postfix() {
  AstExprId expression = parse_primary();

  while (at(TokenKind::LParen) || at(TokenKind::Dot) || at(TokenKind::LBracket)) {
    if (at(TokenKind::LBracket)) {
      if (type_application_base(expression)) {
        const auto next = after_brackets(tokens_, position_) - position_;
        if (at(TokenKind::LParen, next) || at(TokenKind::Dot, next) || attribute_argument_) {
          advance();
          std::vector<AstNamedType> arguments{parse_generic_argument()};
          while (at(TokenKind::Comma)) { advance(); arguments.push_back(parse_generic_argument()); }
          const auto end = expect(TokenKind::RBracket, "expected `]`");
          expression = ast_.add_expr({AstTypeApplyExpr{expression, std::move(arguments)}, {ast_.expr(expression).span.start, end.span.end}});
          continue;
        }
      }
      advance();
      std::optional<AstExprId> start, stop, step;
      if (!at(TokenKind::Colon) && !at(TokenKind::RBracket)) start = parse_expression();
      const bool slice = at(TokenKind::Colon);
      if (slice) {
        advance();
        if (!at(TokenKind::Colon) && !at(TokenKind::RBracket)) stop = parse_expression();
        if (at(TokenKind::Colon)) {
          advance();
          if (!at(TokenKind::RBracket)) step = parse_expression();
        }
      } else if (!start) throw DiagnosticError(DiagnosticKind::Parse, "expected index or slice", current().span);
      const auto close = expect(TokenKind::RBracket, "expected `]` after index or slice");
      const Span span{ast_.expr(expression).span.start, close.span.end};
      expression = slice ? ast_.add_expr({AstSliceExpr{expression, start, stop, step}, span})
                         : ast_.add_expr({AstIndexExpr{expression, *start}, span});
      continue;
    }
    if (at(TokenKind::Dot)) {
      advance();
      const auto name = expect(TokenKind::Identifier, "expected member name after `.`");
      expression = ast_.add_expr({AstMemberExpr{expression, name.text},
                                 {ast_.expr(expression).span.start, name.span.end}});
      continue;
    }
    advance();

    auto [arguments, names] = parse_arguments();

    const Token close =
        expect(TokenKind::RParen, "expected `)` after arguments");

    expression = ast_.add_expr(AstExpr{
        .kind =
            AstCallExpr{
                .callee = expression,
                .arguments = std::move(arguments),
                .argument_names = std::move(names),
            },
        .span = {ast_.expr(expression).span.start, close.span.end},
    });
  }

  return expression;
}

std::pair<std::vector<AstExprId>, std::vector<std::string>> Parser::parse_arguments() {
  std::vector<AstExprId> arguments;
  std::vector<std::string> names;

  if (at(TokenKind::RParen)) {
    return {arguments, names};
  }

  while (true) {
    std::string name;
    if (at(TokenKind::Identifier) && at(TokenKind::Equal, 1)) {
      name = advance().text;
      advance();
    }
    names.push_back(std::move(name));
    arguments.push_back(parse_expression());

    if (!at(TokenKind::Comma)) {
      break;
    }

    advance();

    if (at(TokenKind::RParen)) {
      break;
    }
  }

  return {std::move(arguments), std::move(names)};
}
} // namespace taipan
