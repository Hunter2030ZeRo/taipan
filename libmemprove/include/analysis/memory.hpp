#pragma once

#include "ir/tir.hpp"
#include "analysis/managed_identity.hpp"
#include <cstdint>
#include <memory>
#include <set>
#include <span>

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
    std::vector<bool> defined_in;
};
struct ArrayIdentityFacts {
    // Versions are ValueIds or values.size() + parameter index.
    using Origins = std::set<std::size_t>;
    std::vector<Origins> values;
    std::vector<std::vector<Origins>> incoming;
};
// Paths start at a parameter and follow zero or more pointer loads.
struct PointerOrigin {
    std::size_t root, depth{};
    auto operator<=>(const PointerOrigin&) const = default;
};
struct PointerStore {
    PointerOrigin target, source;
    auto operator<=>(const PointerStore&) const = default;
};
struct PointerSummary {
    std::set<PointerOrigin> returned, written, deallocated;
    std::set<PointerStore> stored;
    bool operator==(const PointerSummary&) const = default;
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
    PointerSummary pointers;
    bool interrupts_lock{};
    bool checks_lock{};
    std::vector<std::size_t> slice_return_parameters;
    std::vector<ResourceDependency> resource_returns;
    // Array values proven to denote a single version initialized at most once.
    // Roots below values.size() name a TIR definition; higher roots name an
    // Array parameter (values.size() + parameter index).
    std::vector<std::optional<std::size_t>> array_backings;
    ArrayIdentityFacts array_identity;
    std::shared_ptr<const managed::Certificate> managed_identity;
    // Number of Buffer write operands authorized by the permission rules.
    std::size_t buffer_writes_checked{};
};
struct Analysis { std::vector<FunctionAnalysis> functions; };
enum class BufferRelease { Guarded, Skip, Direct };
struct BufferDrop {
    std::size_t slot;
    BufferRelease action;
    std::size_t leaf{};
    bool operator==(const BufferDrop&) const = default;
};
struct BufferLifetimePlan {
    // Zero is inactive; equal nonzero labels denote the same active storage.
    using State = std::vector<std::uint16_t>;
    std::size_t slots{};
    // A row is a joint outcome for the result and changed receiver. Labels
    // 1..inputs.size() borrow that input. Higher labels are fresh ownership
    // groups, shared between fields with the same label in this outcome.
    std::vector<managed::Location> inputs;
    std::vector<managed::Output> outputs;
    std::set<State> returns;
    std::vector<std::vector<State>> incoming;
    std::vector<std::vector<BufferDrop>> drops;
};
struct BufferBoundsPlan {
    struct Interval {
        std::int64_t lo{INT64_MIN}, hi{INT64_MAX};
        bool operator==(const Interval&) const = default;
    };
    // Inclusive bounds for each binding, then each TIR value. A Buffer
    // records its byte length. Empty rows represent infeasible blocks.
    using State = std::vector<Interval>;
    std::vector<State> incoming;
    std::set<std::uint32_t> direct;
};
struct FunctionMemoryPlan {
    std::vector<Placement> places;
    std::vector<std::vector<bool>> initialized_in;
    std::vector<std::optional<std::size_t>> array_backings;
    std::vector<std::vector<TirCleanup>> cleanups;
    // Definite availability of resource places, then resource values, in ID
    // order. Empty for functions without managed carriers.
    std::vector<std::vector<bool>> resource_live_in;
    // Definite definitions of every TIR ValueId, before any block instruction.
    std::vector<std::vector<bool>> defined_in;
    // Possible inactive/active states (bit mask) of each execution creation site.
    std::vector<std::vector<std::uint8_t>> execution_in;
    ArrayIdentityFacts array_identity;
    std::shared_ptr<const managed::Certificate> managed_identity;
    // Present only when all managed transfers in the routine are covered.
    std::optional<BufferLifetimePlan> buffer_lifetime;
    // Missing evidence always selects the checked runtime operation.
    std::optional<BufferBoundsPlan> buffer_bounds;
    // Keep site IDs so replay always reports the current source positions.
    std::set<ValueId> automatic_joins;
};
struct MemoryPlan {
    std::vector<FunctionMemoryPlan> functions;
    // One diagnostic per source site, even across exits and generic instances.
    std::set<Span> automatic_task_joins;
};
// One successful dependency-closed result. The driver owns the entries
// throughout analysis and planning. Only the optional's presence is used
// after its facts and lifetime tables have been consumed.
struct OwnershipSnapshot {
    FunctionAnalysis facts;
    std::vector<std::vector<bool>> resource_live_in;
    std::vector<std::vector<std::uint8_t>> execution_in;
    std::set<ValueId> automatic_joins;
    std::optional<BufferBoundsPlan> buffer_bounds;
    std::optional<BufferLifetimePlan> buffer_lifetime;
};
struct OwnershipReplay {
    std::span<std::optional<OwnershipSnapshot>> entries{};
    // A batch cannot use a deferred caller until its inputs are known.
    std::span<const std::uint8_t> deferred{};
    // Earlier batches already inferred facts and physical return rows, but
    // still need all the other planning passes and certificate checks.
    std::span<const std::uint8_t> inferred{};
    bool waiting(std::size_t i) const { return !deferred.empty() && deferred[i]; }
    bool active(std::size_t i) const { return !waiting(i) && !find(i); }
    OwnershipSnapshot* cached(std::size_t i) const {
        return !inferred.empty() && inferred[i] ? nullptr : find(i);
    }
    OwnershipSnapshot* find(std::size_t i) const {
        return i < entries.size() && entries[i] ? &*entries[i] : nullptr;
    }
};
struct AnalysisOptions {
    unsigned max_threads{1};
    unsigned* used_threads{};
    OwnershipReplay replay{};
};
[[nodiscard]] Analysis analyze_memory(const Tir& tir, const AnalysisOptions& options = {});
// Memoize only checks whose complete inputs are one function and its
// initialization/definition rows. Public verify_* always recheck every row.
using LocalProofCache = std::function<bool(const TirFunction&, const FunctionMemoryPlan&)>;
[[nodiscard]] MemoryPlan plan_memory(const Tir& tir, const Analysis& analysis, const LocalProofCache& reuse = {},
                                     OwnershipReplay replay = {});
// Checks only definite binding initialization on all finite CFG paths.
// It is not yet a heap/ownership, FFI, or concurrency proof.
[[nodiscard]] bool verify_initialization(const Tir& tir, const MemoryPlan& plan);
[[nodiscard]] bool verify_value_definitions(const Tir& tir, const MemoryPlan& plan);
[[nodiscard]] bool verify_execution_lifetimes(const Tir& tir, const MemoryPlan& plan);
void check_lock_lifetimes(const Tir& tir, Analysis* analysis = nullptr, OwnershipReplay replay = {});
[[nodiscard]] bool verify_array_identities(const Tir& tir, const MemoryPlan& plan);
[[nodiscard]] bool verify_managed_identities(const Tir& tir, const MemoryPlan& plan);
void infer_buffer_bounds(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay = {});
[[nodiscard]] bool verify_buffer_bounds(const Tir& tir, const MemoryPlan& plan);
void infer_buffer_lifetimes(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay = {});
[[nodiscard]] bool verify_buffer_lifetimes(const Tir& tir, const MemoryPlan& plan);
void infer_execution_lifetimes(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay = {});
// Checks direct resource carrier uses and cleanup schedule consistency,
// not physical allocation identity or the validity of unsafe pointers.
[[nodiscard]] bool verify_resource_carriers(const Tir& tir, const MemoryPlan& plan);
void infer_resource_carriers(const Tir& tir, MemoryPlan& plan, OwnershipReplay replay = {});
// Whether this build checked the native rule table against the Lean model.
[[nodiscard]] bool has_verified_initialization_rules() noexcept;
void analyze_buffers(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis);
void analyze_resources(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis);
void analyze_aggregates(const Tir& tir, Analysis& analysis, OwnershipReplay replay = {});
void check_slice_reuse(const Tir& tir, const TirFunction& function, const managed::Flow& flow,
                       const std::vector<std::vector<managed::Live>>& after,
                       const std::vector<std::optional<std::size_t>>& backings);
void analyze_slices(const Tir& tir, Analysis& analysis, OwnershipReplay replay = {});
void analyze_array_backings(const Tir& tir, Analysis& analysis, OwnershipReplay replay = {});

}
