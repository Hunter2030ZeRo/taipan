#pragma once

#include "module.hpp"

namespace taipan::mem {
inline constexpr std::string_view module = "core.mem";
inline constexpr ModuleExport exports[]{
    {"size_of", "core.mem::size_of"},
    {"align_of", "core.mem::align_of"},
    {"copy", "core.mem::copy"},
    {"fill", "core.mem::fill"},
};
}
