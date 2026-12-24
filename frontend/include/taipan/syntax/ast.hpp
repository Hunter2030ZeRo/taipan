#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include <memory>
#include <map>

#include "taipan/support/ids.hpp"
#include "taipan/support/span.hpp"
#include "taipan/foreign_contracts.hpp"

namespace taipan {

enum class BinaryOp {
  Add,
  Subtract,
  Multiply,
  Divide,
  FloorDivide,
  Modulo,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,

  Less,
  Greater,
  Equal,
  NotEqual,
  LessEqual,
  GreaterEqual,
  And,
  Or,
};

inline constexpr bool is_comparison(BinaryOp op) {
  return op == BinaryOp::Less || op == BinaryOp::Greater ||
         op == BinaryOp::Equal || op == BinaryOp::NotEqual ||
         op == BinaryOp::LessEqual || op == BinaryOp::GreaterEqual;
}

struct AstNamedType {
  std::string name;
  Span span;
  std::vector<AstNamedType> arguments{};
  unsigned pointers{};
  std::optional<std::uint64_t> array_length{};
  // Unevaluated array extent or value argument. A bare name stays ambiguous
  // until the corresponding generic parameter is known.
  std::optional<AstExprId> value_expr{};
  std::string value_type{};
};
struct AstGenericParameter { std::string name; std::optional<AstNamedType> bound; Span span; bool comptime{}; };
struct AstTypeApplyExpr { AstExprId object; std::vector<AstNamedType> arguments; };
struct AstAddressExpr { AstExprId operand; };
struct AstDereferenceExpr { AstExprId operand; };

struct AstIntegerExpr {
  std::string text;
  explicit AstIntegerExpr(std::string text) : text(std::move(text)) {}
  explicit AstIntegerExpr(std::int64_t value) : text(std::to_string(value)) {}
};

struct AstStringExpr {
  std::string value;
};
struct AstCharExpr { std::uint32_t value; };
struct AstFloatExpr { std::string text; };
struct AstNegateExpr { AstExprId operand; };
struct AstBitNotExpr { AstExprId operand; };
struct AstNoneExpr {};
struct AstIsNoneExpr { AstExprId operand; bool negated; };
struct AstPropagateExpr { AstExprId operand; };
struct AstIndexExpr { AstExprId object, index; };
struct AstArrayExpr {
  std::vector<AstExprId> elements;
  // Only folded initialized storage carries spare capacity.
  std::optional<std::uint64_t> capacity{};
};
struct AstSliceExpr {
  AstExprId object;
  std::optional<AstExprId> start, stop, step;
};

struct AstBoolExpr {
  bool value;
};

struct AstNameExpr {
  std::string name;
};

struct AstLambdaParameter { std::string name; Span span; bool capture{}; };
struct AstLambdaExpr { std::vector<AstLambdaParameter> parameters; AstExprId body; };

struct AstBinaryExpr {
  BinaryOp op;
  AstExprId lhs;
  AstExprId rhs;
};

struct AstCallExpr {
  AstExprId callee;
  std::vector<AstExprId> arguments;
  std::vector<std::string> argument_names{};
};

struct AstNotExpr {
  AstExprId operand;
};

struct AstMemberExpr {
  AstExprId object;
  std::string name;
};

using AstExprKind = std::variant<AstIntegerExpr, AstStringExpr, AstCharExpr, AstBoolExpr,
                                 AstNameExpr, AstBinaryExpr, AstCallExpr, AstLambdaExpr, AstNotExpr, AstMemberExpr,
                                 AstFloatExpr, AstNegateExpr, AstBitNotExpr, AstIndexExpr, AstSliceExpr, AstNoneExpr, AstIsNoneExpr, AstPropagateExpr,
                                 AstTypeApplyExpr, AstAddressExpr, AstDereferenceExpr, AstArrayExpr>;

struct AstExpr {
  AstExprKind kind;
  Span span;
  std::optional<AstNamedType> constant_type{};
};

struct AstVariableStmt {
  std::string name;
  AstNamedType type;
  AstExprId initializer;
  bool capture{};
  bool comptime{};
};

struct AstReturnStmt {
  std::optional<AstExprId> value;
};

struct AstAssignStmt {
  std::string name;
  AstExprId value;
};

struct AstFieldAssignStmt {
  AstExprId target;
  AstExprId value;
};

struct AstExprStmt {
  AstExprId value;
};

struct AstIfStmt {
  AstExprId condition;
  std::vector<AstStmtId> yes;
  std::vector<AstStmtId> no;
};

struct AstWhileStmt {
  AstExprId condition;
  std::vector<AstStmtId> body;
  std::vector<AstStmtId> otherwise{};
};

struct AstForStmt {
  std::string name;
  AstExprId iterable;
  std::vector<AstStmtId> body;
  std::vector<AstStmtId> otherwise;
};
struct AstBreakStmt {};
struct AstContinueStmt {};

struct AstPattern {
  enum class Kind { Variant, None, Binding, Boolean } kind;
  std::string owner, name;
  std::vector<std::string> fields;
  bool boolean{};
  Span span;
};
struct AstMatchArm { AstPattern pattern; std::vector<AstStmtId> body; Span span; };
struct AstMatchStmt { AstExprId value; std::vector<AstMatchArm> arms; };
struct AstComptimeStmt { std::vector<AstStmtId> body; };
struct AstUnsafeStmt { std::vector<AstStmtId> body; };
struct AstWithStmt { AstExprId context; std::string name; std::vector<AstStmtId> body; };
struct AstPointerAssignStmt { AstExprId pointer, value; };

using AstStmtKind =
    std::variant<AstVariableStmt, AstAssignStmt, AstFieldAssignStmt, AstReturnStmt, AstExprStmt, AstIfStmt,
                 AstWhileStmt, AstForStmt, AstBreakStmt, AstContinueStmt, AstMatchStmt, AstComptimeStmt, AstUnsafeStmt, AstWithStmt, AstPointerAssignStmt>;

struct AstStmt {
  AstStmtKind kind;
  Span span;
};

struct AstParameter {
  std::string name;
  AstNamedType type;
  Span span;
  bool capture{};
};

struct AstAttribute {
  std::string name;
  std::vector<AstExprId> arguments;
  Span span;
};

struct AstImport { std::string language, header, alias; Span span; std::string source_path{}; };
struct AstImportName { std::string name, alias; Span span; };
struct AstModuleImport {
  std::string module, alias;
  std::vector<AstImportName> names;
  Span span;
};
struct AstForeignFunction {
  std::string symbol;
  bool bridge{};
  std::vector<bool> c_strings;
  std::vector<ForeignParameterContract> contracts{};
};
struct AstForeignAlias { std::string name, type; Span span; std::string identity{}; };
struct AstForeignUnsupported { std::string name, reason; Span span; };
struct AstForeignConstant { std::string name, text; Span span; };

struct AstFunction {
  std::string name;
  std::vector<AstParameter> parameters;
  AstNamedType return_type;
  std::vector<AstStmtId> body;
  Span span;
  std::vector<AstAttribute> attributes;
  std::optional<AstStructId> owner{};
  std::vector<AstGenericParameter> generics{};
  std::optional<AstForeignFunction> foreign{};
};

struct AstField {
  std::string name;
  AstNamedType type;
  Span span;
};

struct AstStruct {
  std::string name;
  std::vector<AstField> fields;
  std::vector<AstFunctionId> methods;
  std::vector<AstAttribute> attributes;
  Span span;
  std::vector<AstGenericParameter> generics{};
};

struct AstProto {
  std::string name;
  std::vector<AstFunction> requirements;
  std::vector<AstAttribute> attributes;
  Span span;
  std::vector<AstGenericParameter> generics{};
};

struct AstEnumVariant { std::string name; std::vector<AstField> fields; Span span; };
struct AstEnum { std::string name; std::vector<AstEnumVariant> variants; Span span; std::vector<AstGenericParameter> generics{}; };

class Ast {
public:
  bool has_comptime{};
  std::vector<AstStmtId> comptime;
  // Layout queries disappear during folding. Keep their concrete subjects
  // for normal semantic validation, including generic protocol constraints.
  mutable std::map<std::string, AstNamedType> comptime_layouts;
  mutable std::map<std::string, AstNamedType> comptime_values;
  // Folded calls also need their concrete protocol bounds checked, even if
  // no runtime specialization of this function is ever emitted.
  mutable std::map<std::string, AstNamedType> comptime_calls;
  std::vector<AstImport> imports;
  std::vector<AstModuleImport> module_imports;
  std::vector<AstForeignAlias> foreign_types;
  std::vector<AstForeignUnsupported> foreign_unsupported;
  std::vector<AstForeignConstant> foreign_constants;
  const Ast* generic_source() const { return generic_source_.get(); }
  const std::vector<AstStmt>& statements() const { return statements_; }
  const std::vector<AstExpr>& expressions() const { return expressions_; }
  void preserve_generic_source(std::shared_ptr<const Ast> source) { generic_source_ = std::move(source); }
  AstStmt& edit_stmt(AstStmtId id) { return statements_.at(id.value); }
  AstExpr& edit_expr(AstExprId id) { return expressions_.at(id.value); }
  void set_declarations(std::vector<AstFunction> functions, std::vector<AstStruct> structures,
                        std::vector<AstEnum> enums, std::vector<AstProto> protocols) {
    functions_ = std::move(functions); structures_ = std::move(structures);
    enums_ = std::move(enums); protocols_ = std::move(protocols);
  }
  AstEnumId add_enum(AstEnum declaration) {
    const AstEnumId id{static_cast<std::uint32_t>(enums_.size())};
    enums_.push_back(std::move(declaration));
    return id;
  }
  const std::vector<AstEnum>& enums() const { return enums_; }
  AstStructId add_struct(AstStruct declaration) {
    const AstStructId id{static_cast<std::uint32_t>(structures_.size())};
    structures_.push_back(std::move(declaration));
    return id;
  }
  AstProtoId add_proto(AstProto declaration) {
    const AstProtoId id{static_cast<std::uint32_t>(protocols_.size())};
    protocols_.push_back(std::move(declaration));
    return id;
  }
  const std::vector<AstStruct>& structures() const { return structures_; }
  const std::vector<AstProto>& protocols() const { return protocols_; }
  const AstStruct& structure(AstStructId id) const { return structures_.at(id.value); }
  const AstProto& protocol(AstProtoId id) const { return protocols_.at(id.value); }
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
  std::shared_ptr<const Ast> generic_source_;
  std::vector<AstEnum> enums_;
  std::vector<AstStruct> structures_;
  std::vector<AstProto> protocols_;
  std::vector<AstExpr> expressions_;
  std::vector<AstStmt> statements_;
  std::vector<AstFunction> functions_;
};

} // namespace taipan
