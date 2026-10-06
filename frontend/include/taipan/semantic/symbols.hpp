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

enum class BuiltinId { Print };

inline std::optional<BuiltinId> find_builtin(std::string_view name) {
  if (name == "print" || name == "Print")
    return BuiltinId::Print;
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
