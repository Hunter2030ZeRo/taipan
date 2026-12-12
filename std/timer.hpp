#pragma once

#include "module.hpp"

namespace taipan::timer {
inline constexpr std::string_view module = "std.timer";
inline constexpr ModuleExport sleep_ms{"sleep_ms", "std.timer::sleep_ms"};
inline constexpr ModuleExport exports[]{sleep_ms};
}
