#pragma once

#include <array>
#include "module.hpp"
#include "taipan/semantic/bits.hpp"

namespace taipan::bits {
inline constexpr std::string_view module = "std.bits";
inline constexpr auto exports = [] {
    std::array<ModuleExport, std::size(bit_functions)> result{};
    std::size_t i = 0;
    for (const auto& f : bit_functions) result[i++] = {f.name(), f.symbol};
    return result;
}();
}
