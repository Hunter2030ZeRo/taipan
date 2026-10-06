#pragma once

#include <string>
#include "analysis/memory.hpp"

namespace taipan {

[[nodiscard]] std::string emit_llvm(const Tir& tir, const MemoryPlan& plan, bool object = false);

}
