#pragma once

#include <string>

namespace taipan {
struct FrontendResult;
struct Tir;
struct Analysis;
struct MemoryPlan;

[[nodiscard]] std::string memory_report_json(const FrontendResult&, const Tir&, const Analysis&, const MemoryPlan&);
}
