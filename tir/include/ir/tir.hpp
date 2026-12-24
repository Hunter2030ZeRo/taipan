#pragma once

#include "ir/ids.hpp"
#include "taipan/semantic/model.hpp"
#include "taipan/syntax/ast.hpp"
#include <optional>
#include <variant>
#include <concepts>

namespace taipan {

struct TirInteger {
  std::uint64_t value{};
  constexpr TirInteger() = default;
  template<std::integral I> constexpr explicit TirInteger(I value) : value(static_cast<std::uint64_t>(value)) {}
};
struct TirChar { std::uint32_t value; };
struct TirStringLiteral {
  std::string value;
};
struct TirFloat { std::string text; };
struct TirNegate { ValueId operand; };
struct TirBitNot { ValueId operand; };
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
struct TirExecutorCreate {
  ExecutorMode mode;
  std::optional<ValueId> workers;
};
struct TirTaskCreate {
  AstFunctionId function;
  std::vector<ValueId> arguments;
  ValueId executor;
};
// Named Task bindings are unique. A join consumes the exact creation site
// and yields the callback's scalar or None result.
struct TirTaskJoin {
  ValueId task;
  PlaceId handle;
};
struct TirBuiltinCall {
  BuiltinId builtin;
  std::vector<ValueId> arguments;
  std::optional<TypeId> type_argument{};
};
struct TirConstruct {
  std::vector<ValueId> arguments;
  std::vector<std::uint32_t> fields;
};
struct TirField {
  ValueId object;
  std::uint32_t index;
};
struct TirUpdateField {
  ValueId object;
  ValueId value;
  std::uint32_t index;
};
struct TirReceiver {
  ValueId call;
};
struct TirNone {};
struct TirEnumConstruct { std::uint32_t variant; std::vector<ValueId> arguments; };
struct TirTag { ValueId object; };
struct TirEnumField { ValueId object; std::uint32_t index; };
struct TirAddress { PlaceId place; std::vector<std::uint32_t> fields; };
struct TirLoad { ValueId pointer; };
struct TirArray { std::vector<ValueId> elements; };
struct TirArrayIndex { ValueId object, index; };
struct TirArrayUpdate { ValueId object, index, value; };
struct TirSlice {
  ValueId object;
  std::optional<ValueId> start, stop, step;
  // Keep the outer Vec as the lifetime root when slicing a nested row.
  std::vector<ValueId> indices{};
};
struct TirSliceIndex { ValueId object, index; };
using TirValueKind = std::variant<TirInteger, TirChar, TirStringLiteral, TirFloat, TirNegate, TirBitNot, TirBool,
                                  TirRead, TirBinary, TirCall, TirExecutorCreate, TirTaskCreate, TirTaskJoin, TirBuiltinCall,
                                  TirConstruct, TirField, TirUpdateField, TirReceiver,
                                  TirNone, TirEnumConstruct, TirTag, TirEnumField, TirAddress, TirLoad,
                                  TirArray, TirArrayIndex, TirArrayUpdate, TirSlice, TirSliceIndex>;
struct TirValue {
  TirValueKind kind;
  TypeId type;
  Span span;
};
// Indexed reads copy owned elements and pop transfers them. In both cases
// the result has an independent lifetime, including reads through a slice.
inline bool acquires_vector_result(const TypeStore& types, const TirValue& value) {
  if (!types.is_owned_storage(value.type)) return false;
  if (std::holds_alternative<TirSliceIndex>(value.kind)) return true;
  const auto* call = std::get_if<TirBuiltinCall>(&value.kind);
  if (!call) return false;
  const auto action = storage_action(call->builtin);
  return action == StorageAction::LoadElement || action == StorageAction::TakeElement
      || (types.is_vec(value.type) && action == StorageAction::Create);
}
struct TirPlace {
  SymbolId symbol;
  TypeId type;
  std::optional<std::size_t> parameter;
  Span span;
  bool capture{};
};
struct TirAssign {
  PlaceId place;
  ValueId value;
  Span span{};
};
struct TirStore { ValueId pointer, value; Span span; };
using TirInstruction = std::variant<ValueId, TirAssign, TirStore>;
struct TirReturn {
  std::optional<ValueId> value;
  std::optional<ValueId> receiver{};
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
// Resource lifetimes end between instructions. An untaken definition has an
// inactive carrier, so a cleanup point may include both arms of a short circuit.
// Values precede bindings; each list is already in cleanup order.
struct TirCleanup {
  std::size_t before_instruction{};
  std::vector<ValueId> values;
  std::vector<PlaceId> places;
  // Creation sites belong to lexical scopes, including discarded Task calls.
  // Join children before releasing ordinary resources; destroy executors last.
  std::vector<ValueId> tasks{};
  std::vector<ValueId> executors{};
};
struct TirBlock {
  BlockId id;
  std::vector<TirInstruction> instructions;
  TirTerminator terminator;
  std::vector<TirCleanup> cleanups{};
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
  bool mutates_receiver{};
  std::vector<AccessMode> parameter_access;
  std::optional<AstForeignFunction> foreign{};
  std::vector<ForeignParameterContract> foreign_contracts{};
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
using TirReplay = std::function<std::optional<TirFunction>(const FunctionInfo&)>;
[[nodiscard]] Tir lower_tir(const Ast &ast, const SemanticModel &semantics, const TirReplay& replay = {},
                            const std::vector<AstFunctionId>& contracts = {});

} // namespace taipan
