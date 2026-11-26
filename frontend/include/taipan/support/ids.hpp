#pragma once

#include <cstdint>
#include <compare>

namespace taipan {

template<typename Tag>
struct Id {
    std::uint32_t value{};

    auto operator<=>(const Id&) const = default;
};

struct AstExprTag;
struct AstStmtTag;
struct AstFunctionTag;
struct AstStructTag;
struct AstProtoTag;
struct AstEnumTag;

struct SymbolTag;
struct TypeTag;

using AstExprId = Id<AstExprTag>;
using AstStmtId = Id<AstStmtTag>;
using AstFunctionId = Id<AstFunctionTag>;
using AstStructId = Id<AstStructTag>;
using AstProtoId = Id<AstProtoTag>;
using AstEnumId = Id<AstEnumTag>;

using SymbolId = Id<SymbolTag>;
using TypeId = Id<TypeTag>;

}
