#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "taipan/support/ids.hpp"
#include "taipan/support/span.hpp"

namespace taipan {

enum class BinaryOp {
  Add,
  Subtract,
  Multiply,
  Divide,

  Less,
  Greater,
  Equal,
};

struct AstNamedType {
  std::string name;
  Span span;
};

struct AstIntegerExpr {
  std::int64_t value;
};

struct AstStringExpr {
  std::string value;
};

struct AstBoolExpr {
  bool value;
};

struct AstNameExpr {
  std::string name;
};

struct AstBinaryExpr {
  BinaryOp op;
  AstExprId lhs;
  AstExprId rhs;
};

struct AstCallExpr {
  AstExprId callee;
  std::vector<AstExprId> arguments;
};

using AstExprKind = std::variant<AstIntegerExpr, AstStringExpr, AstBoolExpr,
                                 AstNameExpr, AstBinaryExpr, AstCallExpr>;

struct AstExpr {
  AstExprKind kind;
  Span span;
};

struct AstVariableStmt {
  std::string name;
  AstNamedType type;
  AstExprId initializer;
};

struct AstReturnStmt {
  std::optional<AstExprId> value;
};

struct AstExprStmt {
  AstExprId value;
};

struct AstIfStmt {
  AstExprId condition;
  std::vector<AstStmtId> yes;
  std::vector<AstStmtId> no;
};

using AstStmtKind =
    std::variant<AstVariableStmt, AstReturnStmt, AstExprStmt, AstIfStmt>;

struct AstStmt {
  AstStmtKind kind;
  Span span;
};

struct AstParameter {
  std::string name;
  AstNamedType type;
  Span span;
};

struct AstAttribute {
  std::string name;
  std::vector<AstExprId> arguments;
  Span span;
};

struct AstFunction {
  std::string name;
  std::vector<AstParameter> parameters;
  AstNamedType return_type;
  std::vector<AstStmtId> body;
  Span span;
  std::vector<AstAttribute> attributes;
};

class Ast {
public:
  [[nodiscard]]
  AstExprId add_expr(AstExpr expr) {
    AstExprId id{static_cast<std::uint32_t>(expressions_.size())};

    expressions_.push_back(std::move(expr));
    return id;
  }

  [[nodiscard]]
  AstStmtId add_stmt(AstStmt stmt) {
    AstStmtId id{static_cast<std::uint32_t>(statements_.size())};

    statements_.push_back(std::move(stmt));
    return id;
  }

  [[nodiscard]]
  AstFunctionId add_function(AstFunction function) {
    AstFunctionId id{static_cast<std::uint32_t>(functions_.size())};

    functions_.push_back(std::move(function));
    return id;
  }

  [[nodiscard]]
  const AstExpr &expr(AstExprId id) const {
    return expressions_.at(id.value);
  }

  [[nodiscard]]
  const AstStmt &stmt(AstStmtId id) const {
    return statements_.at(id.value);
  }

  [[nodiscard]]
  const AstFunction &function(AstFunctionId id) const {
    return functions_.at(id.value);
  }

  [[nodiscard]]
  const std::vector<AstFunction> &functions() const {
    return functions_;
  }

private:
  std::vector<AstExpr> expressions_;
  std::vector<AstStmt> statements_;
  std::vector<AstFunction> functions_;
};

} // namespace taipan
