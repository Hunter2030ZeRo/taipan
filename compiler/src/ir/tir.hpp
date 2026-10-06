#pragma once

#include "ir/ids.hpp"
#include "taipan/semantic/model.hpp"
#include "taipan/syntax/ast.hpp"
#include <optional>
#include <variant>

namespace taipan {

struct TirInteger {
  std::int64_t value;
};
struct TirStringLiteral {
  std::string value;
};
struct TirBool {
  bool value;
};
struct TirRead {
  PlaceId place;
};
struct TirBinary {
  BinaryOp op;
  ValueId lhs;
  ValueId rhs;
};
struct TirCall {
  AstFunctionId function;
  std::vector<ValueId> arguments;
};
struct TirBuiltinCall {
  BuiltinId builtin;
  std::vector<ValueId> arguments;
};
using TirValueKind = std::variant<TirInteger, TirStringLiteral, TirBool,
                                  TirRead, TirBinary, TirCall, TirBuiltinCall>;
struct TirValue {
  TirValueKind kind;
  TypeId type;
  Span span;
};
struct TirPlace {
  SymbolId symbol;
  TypeId type;
  std::optional<std::size_t> parameter;
  Span span;
};
struct TirAssign {
  PlaceId place;
  ValueId value;
};
using TirInstruction = std::variant<ValueId, TirAssign>;
struct TirReturn {
  std::optional<ValueId> value;
};
struct TirJump {
  BlockId target;
};
struct TirBranch {
  ValueId condition;
  BlockId yes;
  BlockId no;
};
using TirTerminator = std::variant<TirReturn, TirJump, TirBranch>;
struct TirBlock {
  BlockId id;
  std::vector<TirInstruction> instructions;
  TirTerminator terminator;
};
struct TirFunction {
  AstFunctionId id;
  std::string name;
  std::vector<TypeId> parameters;
  TypeId return_type;
  std::vector<TirPlace> places;
  std::vector<TirValue> values;
  std::vector<TirBlock> blocks;
  BlockId entry;
  bool no_alloc{};
  bool inline_hint{};
};
struct Tir {
  TypeStore types;
  std::vector<TirFunction> functions;
};
struct TirControlFlow {
  std::vector<std::vector<BlockId>> predecessors;
  std::vector<std::vector<BlockId>> successors;
  std::vector<BlockId> order;
};

[[nodiscard]] TirControlFlow analyze_control_flow(const TirFunction &function);
[[nodiscard]] Tir lower_tir(const Ast &ast, const SemanticModel &semantics);

} // namespace taipan
