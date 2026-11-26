#pragma once

#include "ir/tir.hpp"

namespace taipan {

enum class Ownership { Copy, NonCopy };
enum class Placement { Register, Stack, OwnedHeap };
enum class BindingMutability { Immutable, Mutable };
struct PlaceInfo {
    Ownership ownership{Ownership::Copy};
    std::optional<std::size_t> last_read;
    bool escapes{};
    std::vector<PlaceId> aliases;
    BindingMutability mutability{BindingMutability::Immutable};
    PlaceId initial_value_group{};
    bool address_taken{};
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
    struct ResourceDependency {
        bool receiver{};
        std::vector<std::uint32_t> result_fields;
        std::size_t parameter{};
        std::vector<std::uint32_t> parameter_fields;
    };
    std::vector<PlaceInfo> places;
    FunctionEffects effects;
    std::vector<BlockAnalysis> blocks;
    std::vector<std::size_t> slice_return_parameters;
    std::vector<ResourceDependency> resource_returns;
    // Array values proven to denote a single version initialized at most once.
    // Roots below values.size() name a TIR definition; higher roots name an
    // Array parameter (values.size() + parameter index).
    std::vector<std::optional<std::size_t>> array_backings;
};
struct Analysis { std::vector<FunctionAnalysis> functions; };
struct FunctionMemoryPlan {
    std::vector<Placement> places;
    std::vector<std::vector<bool>> initialized_in;
    std::vector<std::optional<std::size_t>> array_backings;
    std::vector<std::vector<TirCleanup>> cleanups;
};
struct MemoryPlan { std::vector<FunctionMemoryPlan> functions; };
struct AnalysisOptions {
    unsigned max_threads{1};
    unsigned* used_threads{};
};
[[nodiscard]] Analysis analyze_memory(const Tir& tir, const AnalysisOptions& options = {});
[[nodiscard]] MemoryPlan plan_memory(const Tir& tir, const Analysis& analysis);
// Checks only definite binding initialization on all finite CFG paths.
// It is not yet a heap/ownership, FFI, or concurrency proof.
[[nodiscard]] bool verify_initialization(const Tir& tir, const MemoryPlan& plan);
// Whether this build checked the native rule table against the Lean model.
[[nodiscard]] bool has_verified_initialization_rules() noexcept;
void analyze_buffers(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis);
void analyze_resources(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis);
void analyze_aggregates(const Tir& tir, Analysis& analysis);
void analyze_slices(const Tir& tir, Analysis& analysis);
void analyze_array_backings(const Tir& tir, Analysis& analysis);

}
