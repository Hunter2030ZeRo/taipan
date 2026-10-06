#pragma once

#include "ir/tir.hpp"

namespace taipan {

enum class Ownership { Copy };
enum class Placement { Register };
struct PlaceInfo {
    Ownership ownership{Ownership::Copy};
    std::optional<std::size_t> last_read;
    bool escapes{};
    std::vector<PlaceId> aliases;
};
struct FunctionEffects {
    bool may_allocate{};
    bool may_suspend{};
    bool may_spawn{};
    std::vector<AstFunctionId> calls;
};
struct BlockAnalysis {
    std::vector<bool> initialized_in;
    std::vector<bool> initialized_out;
    std::vector<bool> live_in;
    std::vector<bool> live_out;
};
struct FunctionAnalysis {
    std::vector<PlaceInfo> places;
    FunctionEffects effects;
    std::vector<BlockAnalysis> blocks;
};
struct Analysis { std::vector<FunctionAnalysis> functions; };
struct FunctionMemoryPlan { std::vector<Placement> places; };
struct MemoryPlan { std::vector<FunctionMemoryPlan> functions; };
[[nodiscard]] Analysis analyze_memory(const Tir& tir);
[[nodiscard]] MemoryPlan plan_memory(const Tir& tir, const Analysis& analysis);

}
