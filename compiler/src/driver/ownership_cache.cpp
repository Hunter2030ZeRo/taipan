#include "driver/stages.hpp"
#include "driver/codec.hpp"
#include "analysis/dependencies.hpp"

#include <algorithm>

namespace taipan {
namespace {
// Memory proofs refer to places, blocks, values and type IDs, never frontend
// symbol numbers or byte offsets. Diagnostics use the current TIR. Keep the
// separate code generation keys sensitive to absolute checked-operation spans.
std::string group_key(const Tir& tir, const OwnershipGroup& group,
                      const std::vector<std::string>& keys) {
    snapshot::Writer input;
    input.ownership = &group;
    input(group.members.size());
    for (auto id : group.members) input(tir.functions[id]);
    input(group.references.size());
    for (auto ref : group.references) input(tir.functions.at(ref.value).name);
    input(group.types.size());
    for (auto id : group.types) input(id, tir.types.get(id));
    // Order by digest, not traversal number: unrelated roots may move.
    std::vector<std::string> dependencies;
    for (auto id : group.dependencies) dependencies.push_back(keys.at(id));
    std::ranges::sort(dependencies);
    input(dependencies);
    return incremental::digest("ownership-v1", input.bytes);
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
    // A scalar helper contributes to its managed callers' fingerprints
    // even though it does not need its own ownership snapshot.
    std::vector<bool> needed(groups.size());
    for (auto i = groups.size(); i-- > 0;) {
        needed[i] = needed[i] || groups[i].managed;
        if (needed[i]) for (auto dep : groups[i].dependencies) needed[dep] = true;
    }
    std::vector<std::string> keys(groups.size());
    std::vector<bool> missing(groups.size());
    entries_.resize(tir.functions.size());
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (!needed[i]) continue;
        auto& group = groups[i];
        keys[i] = group_key(tir, group, keys);
        if (!group.managed) continue;
        if (std::ranges::any_of(group.dependencies, [&](auto dep) { return missing[dep]; })
            || !restore(tir, group, store_.read(keys[i]), entries_)) {
            missing[i] = true;
            stats_.ownership_misses += group.members.size();
            pending_.push_back({keys[i], std::move(group)});
            continue;
        }
        for (auto id : group.members) {
            const auto& saved = *entries_[id];
            ++stats_.ownership_hits;
            stats_.managed_proof_hits += bool(saved.facts.managed_identity);
            stats_.buffer_lifetime_hits += saved.buffer_lifetime.has_value();
            stats_.execution_hits += !saved.execution_in.empty();
        }
    }
    options.replay = {entries_};
    return analyze_memory(tir, options);
}

void StageCache::publish(const Analysis& analysis, const MemoryPlan& plan) {
    // No partial results from failed inference, alias checks or planning.
    for (const auto& [key, group] : pending_) {
        snapshot::Writer output;
        output.ownership = &group;
        for (auto id : group.members) {
            const auto& memory = plan.functions.at(id);
            output(analysis.functions.at(id), memory.resource_live_in, memory.execution_in,
                   memory.automatic_joins, memory.buffer_bounds, memory.buffer_lifetime);
        }
        save(key, output.bytes);
    }
}
}
