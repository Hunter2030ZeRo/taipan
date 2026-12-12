#pragma once

#include <vector>
#include <optional>
#include <string_view>

#include "taipan/support/ids.hpp"

namespace taipan {

enum class SymbolKind {
  Variable,
  Parameter,
  Function,
  Method,
  Struct,
  Proto,
  Field,
  GenericParameter,
};

enum class BuiltinId { Print, Assert, Range, CheckRangeStep, BufferCreate, BufferRead, BufferWrite, BufferLength,
  Float32, Float64, IntegerConvert, CharConvert, StringFromChar, Length, StringConcat, StringRepeat, StringIndex, StringSlice,
  StringFind, StringCount, StringStartsWith, StringEndsWith, StringRemovePrefix, StringRemoveSuffix,
  StringReplace, StringStrip, StringLStrip, StringRStrip, StringUpper, StringLower,
  Abs, Min, Max, Sum, All, Any, BoolConvert, IntConvert, FloatConvert, Ord, Chr };

inline std::optional<BuiltinId> find_builtin(std::string_view name) {
  if (name == "print" || name == "Print")
    return BuiltinId::Print;
  if (name == "assert") return BuiltinId::Assert;
  if (name == "range") return BuiltinId::Range;
  if (name == "Buffer") return BuiltinId::BufferCreate;
  if (name == "f32") return BuiltinId::Float32;
  if (name == "f64") return BuiltinId::Float64;
  if (name == "i8" || name == "u8" || name == "i16" || name == "u16" || name == "i32" || name == "u32" || name == "i64" || name == "u64") return BuiltinId::IntegerConvert;
  if (name == "char") return BuiltinId::CharConvert;
  if (name == "str") return BuiltinId::StringFromChar;
  if (name == "len") return BuiltinId::Length;
  if (name == "abs") return BuiltinId::Abs;
  if (name == "min") return BuiltinId::Min;
  if (name == "max") return BuiltinId::Max;
  if (name == "sum") return BuiltinId::Sum;
  if (name == "all") return BuiltinId::All;
  if (name == "any") return BuiltinId::Any;
  if (name == "bool") return BuiltinId::BoolConvert;
  if (name == "int") return BuiltinId::IntConvert;
  if (name == "float") return BuiltinId::FloatConvert;
  if (name == "ord") return BuiltinId::Ord;
  if (name == "chr") return BuiltinId::Chr;
  return {};
}

struct LocalSymbol {
  SymbolId id;
  TypeId type;
};

struct FunctionSymbol {
  AstFunctionId id;
  std::vector<TypeId> parameters;
  TypeId return_type;
  TypeId type{};
  bool receiver{};
};

struct ProtoTag;
using ProtoId = Id<ProtoTag>;

struct ProtoConformance {
  TypeId type;
  ProtoId proto;
};

struct GenericSubstitution {
  SymbolId parameter;
  TypeId argument;
};

} // namespace taipan
