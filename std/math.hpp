#pragma once

#include <array>
#include "module.hpp"
#include "taipan/semantic/math.hpp"

namespace taipan::math {
inline constexpr std::string_view module = "std.math";

struct Constant {
    ModuleExport member;
    const char* literal;
};

// Resolve constants as ordinary floating literals, including in the
// standalone frontend. LLVM rounds the decimal spelling in its type context.
inline constexpr Constant constants[]{
    {{"pi", "std.math::pi"}, "3.141592653589793238462643383279502884"},
    {{"tau", "std.math::tau"}, "6.283185307179586476925286766559005768"},
    {{"e", "std.math::e"}, "2.718281828459045235360287471352662498"},
    {{"inf", "std.math::inf"}, "inf"},
    {{"nan", "std.math::nan"}, "nan"},
};

inline constexpr auto exports = [] {
    std::array<ModuleExport, std::size(math_functions) + std::size(constants)> result{};
    std::size_t i = 0;
    for (const auto& f : math_functions) result[i++] = {f.name(), f.symbol};
    for (const auto& c : constants) result[i++] = c.member;
    return result;
}();

inline const char* literal(std::string_view symbol) {
    if (symbol.starts_with("std.math::"))
        for (const auto& c : constants) if (symbol == c.member.symbol) return c.literal;
    return nullptr;
}
}
