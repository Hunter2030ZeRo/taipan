#pragma once

#include "module.hpp"

namespace taipan::alloc {
inline constexpr std::string_view module = "alloc";
inline constexpr ModuleExport box{"Box", "alloc::Box"};
inline constexpr ModuleExport allocate{"allocate", "alloc::allocate"};
inline constexpr ModuleExport deallocate{"deallocate", "alloc::deallocate"};
inline constexpr ModuleExport exports[]{box, allocate, deallocate};
}
