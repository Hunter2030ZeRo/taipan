#pragma once

#include "module.hpp"

namespace taipan::sync {
inline constexpr std::string_view module = "std.sync";
inline constexpr ModuleExport mutex{"Mutex", "std.sync::Mutex"};
inline constexpr ModuleExport rwlock{"RwLock", "std.sync::RwLock"};
inline constexpr ModuleExport exports[]{mutex, rwlock};

inline bool is_lock(std::string_view symbol) {
    return symbol == mutex.symbol || symbol == rwlock.symbol;
}
}
