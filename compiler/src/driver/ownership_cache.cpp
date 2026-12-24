#include "driver/stages.hpp"
#include "driver/codec.hpp"
#include "analysis/dependencies.hpp"

#include <algorithm>

namespace taipan {
namespace {
// Memory proofs refer to places, blocks, values and type IDs, never frontend
// symbol numbers or byte offsets. Diagnostics use the current TIR. Keep the
// separate code generation keys sensitive to absolute checked-operation spans.
std::string body_key(const Tir& tir, const OwnershipGroup& group) {
    snapshot::Writer input;
    input.ownership = &group;
    input(group.members.size());
    for (auto id : group.members) input(tir.functions[id]);
    input(group.references.size());
    for (auto ref : group.references) {
        const auto& f = tir.functions.at(ref.value);
        // Signatures use the local type table of the call operands/results.
        input(f.name, f.parameters, f.return_type, f.mutates_receiver, f.parameter_access,
              bool(f.foreign), f.foreign_contracts, f.no_alloc);
    }
    input(group.types.size());
    for (auto id : group.types) input(id, tir.types.get(id));
    return incremental::digest("ownership-body-v2", input.bytes);
}

// Only include observations available to a caller. Local slots, drop sites,
// call lists and control-flow rows may change without changing this interface.
std::string contract(const FunctionAnalysis& facts, const std::optional<BufferLifetimePlan>& physical) {
    snapshot::Writer out;
    out(facts.effects.may_allocate, facts.effects.may_suspend, facts.effects.may_spawn,
        facts.interrupts_lock, facts.pointers, facts.slice_return_parameters, facts.resource_returns);
    // A local pointer can add a certificate without any observable effect.
    // Use the same empty access/write sets as aggregate analysis in that case.
    const auto* summary = facts.managed_identity ? &facts.managed_identity->summary : nullptr;
    auto any = [](const auto& paths) { return !paths.empty(); };
    const bool shared = summary && (!summary->storage_changes.empty() || !summary->lock_conflicts.empty() || !summary->lock_borrows.empty() || !summary->outputs.empty()
        || std::ranges::any_of(summary->accesses, any) || std::ranges::any_of(summary->writes, any));
    out(shared);
    if (shared) out(*summary);
    // Only calls with physical input or output cells read these rows.
    const bool transfers = physical && (!physical->inputs.empty() || !physical->outputs.empty());
    out(transfers);
    if (transfers) out(physical->inputs, physical->outputs, physical->returns);
    return incremental::digest("memory-contract-v4", out.bytes);
}

std::string proof_key(const std::string& body, const OwnershipGroup& group,
                      const std::vector<std::string>& contracts) {
    snapshot::Writer input;
    input(body);
    // Bind each reference to its own summary, even if two helpers exchange
    // contracts. Intra-component calls are covered by the combined body.
    for (auto ref : group.references)
        if (!std::ranges::binary_search(group.members, ref.value))
            input(contracts.at(ref.value));
    return incremental::digest("ownership-v6", input.bytes);
}

bool uses(const Tir& tir, const TirFunction& f, TypeKind kind) {
    auto has = [&](TypeId type) { return tir.types.get(type).kind == kind; };
    return has(f.return_type) || std::ranges::any_of(f.parameters, has)
        || std::ranges::any_of(f.places, has, &TirPlace::type)
        || std::ranges::any_of(f.values, has, &TirValue::type);
}

bool restore(const Tir& tir, const OwnershipGroup& group, std::string_view bytes,
             std::vector<std::optional<OwnershipSnapshot>>& entries) {
    if (bytes.empty()) return false;
    // Decode and check the whole recursive component before exposing any
    // summary to an upstream caller or a parallel worker.
    std::vector<OwnershipSnapshot> batch(group.members.size());
    try {
        snapshot::Reader reader{bytes};
        reader.ownership = &group;
        for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto& f = tir.functions[group.members[i]];
            auto& item = batch[i];
            reader(item);
            if (item.facts.places.size() != f.places.size() || item.facts.blocks.size() != f.blocks.size()
                || item.facts.array_backings.size() != f.values.size()) return false;
            for (auto site : item.automatic_joins)
                if (site.value >= f.values.size() || !std::holds_alternative<TirTaskCreate>(f.values[site.value].kind))
                    return false;
        }
        reader.finish();
    } catch (const snapshot::Invalid&) { return false; }
    for (std::size_t i = 0; i < batch.size(); ++i) entries[group.members[i]] = std::move(batch[i]);
    return true;
}
}

Analysis StageCache::analyze(const Tir& tir, AnalysisOptions options) {
    if (store_.dir.empty()) return analyze_memory(tir, options);
    auto groups = ownership_groups(tir);
    // Scalar helpers of managed callers can also suspend or allocate.
    std::vector<bool> needed(groups.size());
    for (auto i = groups.size(); i-- > 0;) {
        needed[i] = needed[i] || groups[i].managed;
        if (needed[i]) for (auto dep : groups[i].dependencies) needed[dep] = true;
    }
    const auto count = tir.functions.size();
    entries_.resize(count);
    inferred_.resize(count);
    contracts_.resize(count);
    std::vector<std::string> bodies(groups.size());
    for (std::size_t i = 0; i < groups.size(); ++i)
        if (needed[i]) bodies[i] = body_key(tir, groups[i]);

    unsigned peak = 1;
    for (;;) {
        std::vector<std::uint8_t> deferred(count);
        bool blocked = false;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            auto& group = groups[i];
            if (!needed[i] || entries_[group.members.front()]) continue;
            bool ready = true, waiting = false;
            for (auto dep : group.dependencies) {
                const auto first = groups[dep].members.front();
                ready &= entries_[first].has_value();
                waiting |= deferred[first];
            }
            // A body marker is only a scheduling hint. It never authorizes a
            // hit. With an empty cache the entire graph runs in one batch.
            if (waiting || (!ready && store_.read(bodies[i]) == "seen")) {
                for (auto id : group.members) deferred[id] = 1;
                blocked = true;
                continue;
            }
            if (!ready || !restore(tir, group, store_.read(proof_key(bodies[i], group, contracts_)), entries_)) {
                stats_.ownership_misses += group.members.size();
                pending_.push_back({bodies[i], group});
                continue;
            }
            for (auto id : group.members) {
                const auto& saved = *entries_[id];
                contracts_[id] = contract(saved.facts, saved.buffer_lifetime);
                ++stats_.ownership_hits;
                stats_.managed_proof_hits += bool(saved.facts.managed_identity);
                stats_.buffer_lifetime_hits += saved.buffer_lifetime.has_value();
                stats_.execution_hits += !saved.execution_in.empty();
                stats_.lock_hits += saved.facts.checks_lock;
                stats_.pointer_hits += uses(tir, tir.functions[id], TypeKind::Pointer);
                stats_.slice_hits += uses(tir, tir.functions[id], TypeKind::Slice);
            }
        }
        // A scalar-only root may share a helper with a blocked group. Run
        // uncached roots in the last batch, when every helper is available.
        if (blocked) for (std::size_t i = 0; i < groups.size(); ++i)
            if (!needed[i]) for (auto id : groups[i].members) deferred[id] = 1;
        options.replay = {entries_, deferred};
        auto analysis = analyze_memory(tir, options);
        if (options.used_threads) {
            peak = std::max(peak, *options.used_threads);
            *options.used_threads = peak;
        }
        if (!blocked) return analysis;

        // Joint return rows distinguish borrowed and fresh fields even where
        // the logical may-alias sets agree. Solve them before waking callers.
        MemoryPlan partial;
        partial.functions.resize(count);
        for (std::size_t i = 0; i < count; ++i) if (!deferred[i] && !entries_[i]) {
            auto& memory = partial.functions[i];
            memory.managed_identity = analysis.functions[i].managed_identity;
            for (const auto& block : tir.functions[i].blocks) memory.cleanups.push_back(block.cleanups);
        }
        infer_buffer_lifetimes(tir, partial, options.replay);
        for (std::size_t i = 0; i < count; ++i) if (!deferred[i]) {
            if (!entries_[i]) {
                entries_[i].emplace();
                inferred_[i] = 1;
                contracts_[i] = contract(analysis.functions[i], partial.functions[i].buffer_lifetime);
            }
            entries_[i]->facts = std::move(analysis.functions[i]);
            entries_[i]->buffer_lifetime = std::move(partial.functions[i].buffer_lifetime);
        }
    }
}

void StageCache::publish(const Analysis& analysis, const MemoryPlan& plan) {
    for (const auto& pending : pending_)
        for (auto id : pending.group.members) if (contracts_[id].empty())
            contracts_[id] = contract(analysis.functions[id], plan.functions[id].buffer_lifetime);
    // No partial results from failed inference, alias checks or planning.
    for (const auto& [body, group] : pending_) {
        snapshot::Writer output;
        output.ownership = &group;
        for (auto id : group.members) {
            const auto& memory = plan.functions.at(id);
            output(analysis.functions.at(id), memory.resource_live_in, memory.execution_in,
                   memory.automatic_joins, memory.buffer_bounds, memory.buffer_lifetime);
        }
        save(proof_key(body, group, contracts_), output.bytes);
        if (!group.dependencies.empty()) save(body, "seen");
    }
}
}
