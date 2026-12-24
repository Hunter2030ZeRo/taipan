#pragma once

#include "module.hpp"

namespace taipan::collections {
inline constexpr std::string_view module = "std.collections";
inline constexpr ModuleExport map{"HashMap", "std.collections::HashMap"};
inline constexpr ModuleExport set{"Set", "std.collections::Set"};
inline constexpr ModuleExport exports[]{map, set};

inline bool is_collection(std::string_view symbol) {
    return symbol == map.symbol || symbol == set.symbol;
}
}
