#pragma once

#include "module.hpp"

namespace taipan::ptr {
inline constexpr std::string_view module = "core.ptr";
inline constexpr ModuleExport exports[]{
    {"null", "core.ptr::null"},
    {"is_null", "core.ptr::is_null"},
    {"equal", "core.ptr::equal"},
    {"offset", "core.ptr::offset"},
};
}
