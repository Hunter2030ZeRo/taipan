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

struct SymbolTag;
struct TypeTag;

using AstExprId = Id<AstExprTag>;
using AstStmtId = Id<AstStmtTag>;
using AstFunctionId = Id<AstFunctionTag>;

using SymbolId = Id<SymbolTag>;
using TypeId = Id<TypeTag>;

}
