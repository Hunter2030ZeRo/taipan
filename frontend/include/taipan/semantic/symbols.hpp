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
  VecCreate, VecAppend, VecPop, VecRead, VecWrite, VecLength,
  BoxCreate, BoxGet, BoxSet, AllocAllocate, AllocDeallocate,
  SyncCreate, SyncRead, SyncWrite, SyncReplace, SyncUnlock,
  Float32, Float64, IntegerConvert, CharConvert, StringFromChar, Length, StringConcat, StringRepeat, StringIndex, StringSlice,
  StringSplit, StringRSplit, StringSplitLines, StringJoin,
  StringFind, StringRFind, StringCount, StringStartsWith, StringEndsWith,
  StringReplace, StringStrip, StringLStrip, StringRStrip, StringUpper, StringLower, StringCasefold,
  StringIsAlpha, StringIsAlnum, StringIsAscii, StringIsDecimal, StringIsDigit, StringIsNumeric,
  StringIsSpace, StringIsLower, StringIsUpper, StringIsTitle, StringIsPrintable,
  TaskYield, TaskWaitReadable, TaskWaitWritable, TaskReadByte, TaskWriteByte,
  Abs, Min, Max, Sum, All, Any, BoolConvert, IntConvert, FloatConvert, Ord, Chr, StringConvert, Bin, Oct, Hex,
  PtrNull, PtrIsNull, PtrEqual, PtrOffset,
  BitsCountOnes, BitsLeadingZeros, BitsTrailingZeros, BitsReverse, BitsSwapBytes, BitsRotateLeft, BitsRotateRight,
  MemSizeOf, MemAlignOf, MemCopy, MemFill,
  StatsMean, StatsMedian, StatsVariance, StatsPvariance, StatsStdev, StatsPstdev,
  MathSqrt, MathCbrt, MathExp, MathExpm1, MathLog, MathLog2,
  MathLog10, MathLog1p, MathPow, MathFabs, MathHypot, MathCopysign,
  MathFmod, MathRemainder, MathSin, MathCos, MathTan, MathAsin,
  MathAcos, MathAtan, MathAtan2, MathDegrees, MathRadians, MathFloor,
  MathCeil, MathTrunc, MathIsfinite, MathIsinf, MathIsnan,
  MathExp2, MathSinh, MathCosh, MathTanh, MathAsinh, MathAcosh, MathAtanh,
  MathErf, MathErfc, MathNextafter, MathIsclose,
  IoReadLine, IoReadAll, IoWrite, IoWriteLine, IoWriteError, IoFlush,
  FsReadText, FsWriteText, FsAppendText, FsCurrentDir, FsFileSize, FsMakeDir, FsRemoveDir, FsRemoveFile, FsRename, FsExists, FsIsFile, FsIsDir,
  PathJoin, PathBaseName, PathDirName, PathStem, PathExtension, PathNormalize, PathIsAbsolute,
  RandomSeed, RandomRandom, RandomRandint, RandomRandrange, RandomUniform,
  TimeTime, TimeTimeNs, TimeMonotonic, TimeMonotonicNs, TimePerfCounter, TimePerfCounterNs, TimeProcessTime, TimeProcessTimeNs, TimeSleep, TimeSleepMs,
  FsReadBytes, FsWriteBytes, FsAppendBytes,
  CollectionCreate, CollectionLength, CollectionContains, CollectionRemove, MapRead, MapGet, MapWrite, SetAdd, CString,
  StorageCapacity, StorageReallocate, StorageInitialize, StorageRelease };

std::optional<BuiltinId> find_hosted_builtin(std::string_view symbol);
std::optional<BuiltinId> find_math_builtin(std::string_view symbol);

std::optional<BuiltinId> find_bits_builtin(std::string_view symbol);
std::optional<BuiltinId> find_statistics_builtin(std::string_view symbol);

inline constexpr bool is_statistic(BuiltinId op) {
  switch (op) {
  case BuiltinId::StatsMean: case BuiltinId::StatsMedian:
  case BuiltinId::StatsVariance: case BuiltinId::StatsPvariance:
  case BuiltinId::StatsStdev: case BuiltinId::StatsPstdev: return true;
  default: return false;
  }
}

// Primitive contracts seed inference. User functions and methods compose
// these operations through their actual parameter and result field paths.
enum class StorageAction { None, Read, Write, LoadElement, StoreElement, TakeElement, Create, Reallocate, Release };

inline constexpr StorageAction storage_action(BuiltinId op) {
  switch (op) {
  case BuiltinId::BufferCreate: case BuiltinId::BoxCreate:
  case BuiltinId::VecCreate: case BuiltinId::CollectionCreate:
  case BuiltinId::StringSplit: case BuiltinId::StringRSplit: case BuiltinId::StringSplitLines:
    return StorageAction::Create;
  case BuiltinId::StorageCapacity:
  case BuiltinId::BufferRead: case BuiltinId::BufferLength: case BuiltinId::VecLength:
  case BuiltinId::BoxGet: case BuiltinId::CollectionLength: case BuiltinId::CollectionContains:
  case BuiltinId::MapRead: case BuiltinId::MapGet:
    return StorageAction::Read;
  case BuiltinId::BufferWrite: case BuiltinId::BoxSet: case BuiltinId::MapWrite:
  case BuiltinId::SetAdd: case BuiltinId::CollectionRemove:
    return StorageAction::Write;
  case BuiltinId::VecRead: return StorageAction::LoadElement;
  case BuiltinId::StorageReallocate: return StorageAction::Reallocate;
  case BuiltinId::StorageRelease: return StorageAction::Release;
  case BuiltinId::StorageInitialize:
  case BuiltinId::VecAppend: case BuiltinId::VecWrite: return StorageAction::StoreElement;
  case BuiltinId::VecPop: return StorageAction::TakeElement;
  default: return StorageAction::None;
  }
}

inline constexpr bool writes_storage(BuiltinId op) {
  const auto action = storage_action(op);
  return action == StorageAction::Write || action == StorageAction::StoreElement || action == StorageAction::TakeElement
      || action == StorageAction::Reallocate || action == StorageAction::Release;
}

inline std::optional<BuiltinId> find_builtin(std::string_view name) {
  if (name == "alloc::allocate") return BuiltinId::AllocAllocate;
  if (name == "alloc::deallocate") return BuiltinId::AllocDeallocate;
  if (name == "core.ptr::null") return BuiltinId::PtrNull;
  if (name == "core.ptr::is_null") return BuiltinId::PtrIsNull;
  if (name == "core.ptr::equal") return BuiltinId::PtrEqual;
  if (name == "core.ptr::offset") return BuiltinId::PtrOffset;
  if (name.starts_with("std.bits::")) return find_bits_builtin(name);
  if (name == "print" || name == "Print")
    return BuiltinId::Print;
  if (name == "assert") return BuiltinId::Assert;
  if (name == "std.concurrent::yield_now") return BuiltinId::TaskYield;
  if (name.starts_with("std.math::")) return find_math_builtin(name);
  if (name.starts_with("std.statistics::")) return find_statistics_builtin(name);
  if (name == "std.concurrent::wait_readable") return BuiltinId::TaskWaitReadable;
  if (name == "std.concurrent::wait_writable") return BuiltinId::TaskWaitWritable;
  if (name == "std.concurrent::read_byte") return BuiltinId::TaskReadByte;
  if (name == "std.concurrent::write_byte") return BuiltinId::TaskWriteByte;
  if (name.starts_with("std.")) return find_hosted_builtin(name);
  if (name == "core.mem::size_of") return BuiltinId::MemSizeOf;
  if (name == "core.mem::align_of") return BuiltinId::MemAlignOf;
  if (name == "core.mem::copy") return BuiltinId::MemCopy;
  if (name == "core.mem::fill") return BuiltinId::MemFill;
  if (name == "range") return BuiltinId::Range;
  if (name == "Buffer") return BuiltinId::BufferCreate;
  if (name == "f32") return BuiltinId::Float32;
  if (name == "f64") return BuiltinId::Float64;
  if (name == "i8" || name == "u8" || name == "i16" || name == "u16" || name == "i32" || name == "u32"
      || name == "i64" || name == "u64" || name == "isize" || name == "usize") return BuiltinId::IntegerConvert;
  if (name == "char") return BuiltinId::CharConvert;
  if (name == "str") return BuiltinId::StringConvert;
  if (name == "bin") return BuiltinId::Bin;
  if (name == "oct") return BuiltinId::Oct;
  if (name == "hex") return BuiltinId::Hex;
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
