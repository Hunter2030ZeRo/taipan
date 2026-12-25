#pragma once
#include "ir/tir.hpp"
#include "taipan/modules.hpp"

namespace taipan {
// The final count functions are the same adapters used by native property tests.
std::string verify_contracts(const Tir& tir, std::size_t count, std::string* json, const SourceMap& sources);
}
