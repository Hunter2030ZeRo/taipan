#include "taipan/semantic/semantic.hpp"

#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/ast.hpp"
#include <limits>

namespace taipan {

TypeId Semantic::resolve_type(const AstNamedType &type) const {
  if (type.name == "i32")
    return model_.types.i32();
  if (type.name == "i64")
    return model_.types.i64();
  if (type.name == "u32")
    return model_.types.u32();
  if (type.name == "bool")
    return model_.types.boolean();
  if (type.name == "None")
    return model_.types.void_type();
  throw DiagnosticError(DiagnosticKind::Semantic, "unknown type: " + type.name,
                        type.span);
}

void Semantic::require_type(TypeId actual, TypeId expected, Span span) const {
  if (actual != expected) {
    throw DiagnosticError(DiagnosticKind::Semantic,
                          "expected " +
                              std::string(model_.types.name(expected)) +
                              ", got " + std::string(model_.types.name(actual)),
                          span);
  }
}

std::optional<TypeId> Semantic::known_type(AstExprId id) const {
  const auto &expr = ast_.expr(id);
  if (std::holds_alternative<AstStringExpr>(expr.kind))
    return model_.types.string_literal();
  if (std::holds_alternative<AstBoolExpr>(expr.kind))
    return model_.types.boolean();
  if (const auto *name = std::get_if<AstNameExpr>(&expr.kind)) {
    if (const auto found = locals_.find(name->name); found != locals_.end())
      return found->second.type;
  }
  if (const auto *call = std::get_if<AstCallExpr>(&expr.kind)) {
    if (const auto *name =
            std::get_if<AstNameExpr>(&ast_.expr(call->callee).kind)) {
      if (!locals_.contains(name->name)) {
        if (const auto found = functions_.find(name->name);
            found != functions_.end())
          return found->second.return_type;
        if (find_builtin(name->name))
          return model_.types.void_type();
      }
    }
  }
  if (const auto *binary = std::get_if<AstBinaryExpr>(&expr.kind)) {
    if (binary->op == BinaryOp::Less || binary->op == BinaryOp::Greater ||
        binary->op == BinaryOp::Equal)
      return model_.types.boolean();
    const auto lhs = known_type(binary->lhs);
    return lhs ? lhs : known_type(binary->rhs);
  }
  return {};
}

TypeId Semantic::expression(AstExprId id, std::optional<TypeId> expected) {
  const auto &expr = ast_.expr(id);
  std::optional<SymbolId> symbol;
  TypeId type;
  if (const auto *integer = std::get_if<AstIntegerExpr>(&expr.kind)) {
    if (!expected || !model_.types.is_integer(*expected)) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "integer literal requires an integer type context",
                            expr.span);
    }
    type = *expected;
    const auto value = integer->value;
    if ((type == model_.types.i32() &&
         (value < std::numeric_limits<std::int32_t>::min() ||
          value > std::numeric_limits<std::int32_t>::max())) ||
        (type == model_.types.u32() &&
         (value < 0 || static_cast<std::uint64_t>(value) >
                           std::numeric_limits<std::uint32_t>::max()))) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "integer literal out of range for " +
                                std::string(model_.types.name(type)),
                            expr.span);
    }
  } else if (std::holds_alternative<AstStringExpr>(expr.kind)) {
    type = model_.types.string_literal();
  } else if (std::holds_alternative<AstBoolExpr>(expr.kind)) {
    type = model_.types.boolean();
  } else if (const auto *name = std::get_if<AstNameExpr>(&expr.kind)) {
    const auto found = locals_.find(name->name);
    if (found == locals_.end()) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unknown local: " + name->name, expr.span);
    }
    type = found->second.type;
    symbol = found->second.id;
  } else if (const auto *binary = std::get_if<AstBinaryExpr>(&expr.kind)) {
    if (binary->op == BinaryOp::Divide) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "division awaits rounding and failure semantics",
                            expr.span);
    }
    const bool comparison = binary->op == BinaryOp::Less ||
                            binary->op == BinaryOp::Greater ||
                            binary->op == BinaryOp::Equal;
    auto operand_type = known_type(binary->lhs);
    if (!operand_type)
      operand_type = known_type(binary->rhs);
    if (!operand_type && !comparison)
      operand_type = expected;
    if (!operand_type) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "operands require a concrete type context",
                            expr.span);
    }
    if (!model_.types.is_integer(*operand_type) &&
        !(binary->op == BinaryOp::Equal &&
          *operand_type == model_.types.boolean())) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "invalid binary operand type", expr.span);
    }
    expression(binary->lhs, operand_type);
    expression(binary->rhs, operand_type);
    type = comparison ? model_.types.boolean() : *operand_type;
  } else {
    const auto &call = std::get<AstCallExpr>(expr.kind);
    const auto *name = std::get_if<AstNameExpr>(&ast_.expr(call.callee).kind);
    if (!name || locals_.contains(name->name)) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "expected direct function call",
                            ast_.expr(call.callee).span);
    }
    const auto found = functions_.find(name->name);
    const auto builtin = find_builtin(name->name);
    if (found == functions_.end() && builtin) {
      if (functions_.contains("__taipan_print")) {
        throw DiagnosticError(
            DiagnosticKind::Semantic,
            "print runtime symbol conflicts with user function: __taipan_print",
            ast_.expr(call.callee).span);
      }
      if (call.arguments.size() != 1) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "print requires exactly one argument", expr.span);
      }
      const auto argument = call.arguments.front();
      const auto argument_type =
          known_type(argument).value_or(model_.types.i64());
      if (!model_.types.is_integer(argument_type) &&
          argument_type != model_.types.boolean() &&
          argument_type != model_.types.string_literal()) {
        throw DiagnosticError(
            DiagnosticKind::Semantic,
            "print requires an integer or bool or string literal argument",
            ast_.expr(argument).span);
      }
      expression(argument, argument_type);
      type = model_.types.void_type();
      model_.expressions.emplace(
          call.callee,
          ExpressionInfo{model_.types.function_type({argument_type}, type),
                         {},
                         {},
                         *builtin});
    } else if (found == functions_.end()) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unknown function: " + name->name,
                            ast_.expr(call.callee).span);
    } else {
      const auto &function = found->second;
      if (call.arguments.size() != function.parameters.size()) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "incorrect argument count for " + name->name,
                              expr.span);
      }
      for (std::size_t i = 0; i < call.arguments.size(); ++i) {
        expression(call.arguments[i], function.parameters[i]);
      }
      type = function.return_type;
      model_.expressions.emplace(
          call.callee, ExpressionInfo{function.type, {}, function.id});
    }
  }
  if (expected)
    require_type(type, *expected, expr.span);
  model_.expressions.emplace(id, ExpressionInfo{type, symbol, {}});
  return type;
}

bool Semantic::statements(const std::vector<AstStmtId> &body,
                          TypeId return_type) {
  bool returned = false;
  for (const auto id : body) {
    const auto &stmt = ast_.stmt(id);
    if (returned)
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unreachable statement after return", stmt.span);
    if (const auto *variable = std::get_if<AstVariableStmt>(&stmt.kind)) {
      if (locals_.contains(variable->name)) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "duplicate local: " + variable->name, stmt.span);
      }
      const auto type = resolve_type(variable->type);
      if (type == model_.types.void_type())
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "None is only allowed as a return type",
                              variable->type.span);
      expression(variable->initializer, type);
      const SymbolId symbol{next_symbol_++};
      locals_.emplace(variable->name, LocalSymbol{symbol, type});
      model_.variables.emplace(id, VariableInfo{symbol, type});
    } else if (const auto *expr = std::get_if<AstExprStmt>(&stmt.kind)) {
      (void)expression(expr->value);
    } else if (const auto *branch = std::get_if<AstIfStmt>(&stmt.kind)) {
      expression(branch->condition, model_.types.boolean());
      const auto outer = locals_;
      const bool yes_returns = statements(branch->yes, return_type);
      locals_ = outer;
      const bool no_returns = statements(branch->no, return_type);
      locals_ = outer;
      returned = yes_returns && no_returns;
    } else {
      const auto &return_stmt = std::get<AstReturnStmt>(stmt.kind);
      if (return_type == model_.types.void_type()) {
        if (return_stmt.value)
          throw DiagnosticError(DiagnosticKind::Semantic,
                                "None function cannot return a value", stmt.span);
      } else {
        if (!return_stmt.value)
          throw DiagnosticError(DiagnosticKind::Semantic,
                                "return requires a value", stmt.span);
        expression(*return_stmt.value, return_type);
      }
      returned = true;
    }
  }
  return returned;
}

SemanticModel Semantic::analyze() {
  for (const auto &function : ast_.functions()) {
    FunctionSymbol symbol{
        AstFunctionId{static_cast<std::uint32_t>(functions_.size())},
        {},
        resolve_type(function.return_type)};
    for (const auto &parameter : function.parameters) {
      const auto type = resolve_type(parameter.type);
      if (type == model_.types.void_type())
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "None is only allowed as a return type",
                              parameter.type.span);
      symbol.parameters.push_back(type);
    }
    symbol.type =
        model_.types.function_type(symbol.parameters, symbol.return_type);
    if (!functions_.emplace(function.name, symbol).second) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "duplicate function: " + function.name,
                            function.span);
    }
  }
  for (const auto &function : ast_.functions()) {
    locals_.clear();
    const auto &signature = functions_.at(function.name);
    FunctionInfo result;
    result.id = signature.id;
    result.return_type = signature.return_type;
    for (const auto &attribute : function.attributes) {
      if (attribute.name != "inline" && attribute.name != "no_alloc") {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "unsupported declaration attribute: " +
                                  attribute.name,
                              attribute.span);
      }
      if (!attribute.arguments.empty()) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "attribute does not accept arguments: " +
                                  attribute.name,
                              attribute.span);
      }
      if (attribute.name == "inline")
        result.inline_hint = true;
      else
        result.no_alloc = true;
    }
    for (std::size_t i = 0; i < function.parameters.size(); ++i) {
      const auto &parameter = function.parameters[i];
      const SymbolId symbol{next_symbol_++};
      const auto type = signature.parameters[i];
      if (!locals_.emplace(parameter.name, LocalSymbol{symbol, type}).second) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "duplicate parameter: " + parameter.name,
                              parameter.span);
      }
      result.parameters.push_back({symbol, type, AccessMode::Inferred});
    }
    const bool returns = statements(function.body, signature.return_type);
    if (!returns && signature.return_type != model_.types.void_type())
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "function must return a value on every path",
                            function.span);
    model_.functions.push_back(std::move(result));
  }
  return std::move(model_);
}

} // namespace taipan
