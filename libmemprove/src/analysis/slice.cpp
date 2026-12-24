#include "analysis/memory.hpp"
#include "container_rules.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <set>

namespace taipan {
TypeId managed::leaf_type(const TypeStore& types, TypeId type, const managed::Path& path) {
    for (auto field : path) {
        if (types.get(type).kind == TypeKind::Slice) type = types.get(type).parameters.front();
        if (types.wraps_vector(type)) type = types.get(type).parameters.front();
        type = types.vector_base(type);
        const auto& shape = types.get(type);
        type = shape.parameters.at(shape.kind == TypeKind::Array ? 0 : field);
    }
    return type;
}

// Reuse field-sensitive origins and backwards demand. A view derived from a
// local backing carries its construction site even through projections,
// forwarded calls, sub-slices and receiver updates.
void check_slice_reuse(const Tir& tir, const TirFunction& f, const managed::Flow& flow,
                       const std::vector<std::vector<managed::Live>>& after,
                       const std::vector<std::optional<std::size_t>>& backings) {
    if (std::ranges::none_of(f.values, [](const auto& v) { return std::holds_alternative<TirSlice>(v.kind); })) return;
    for (auto block : analyze_control_flow(f).order) {
        auto state = flow.incoming.at(block.value).values;
        const auto& instructions = f.blocks[block.value].instructions;
        for (std::size_t i = 0; i < instructions.size(); ++i) {
            if (const auto* assign = std::get_if<TirAssign>(&instructions[i])) {
                state[assign->place.value] = flow.values[assign->value.value];
                continue;
            }
            const auto* site = std::get_if<ValueId>(&instructions[i]);
            if (!site) continue;
            const auto& value = f.values[site->value];
            const auto* view = std::get_if<TirSlice>(&value.kind);
            if (!view || tir.types.get(f.values[view->object.value].type).kind == TypeKind::Slice) continue;
            if (backings.at(view->object.value)) continue;
            auto check = [&](const managed::Data& data, const managed::Demand& demand) {
                for (const auto& path : demand) {
                    const auto found = data.find(path);
                    if (found == data.end()) continue;
                    for (const auto& root : found->second)
                        if (!root.input && root.index == site->value)
                            throw DiagnosticError(DiagnosticKind::Semantic,
                                "Slice backing would be overwritten by a later loop iteration while an earlier view is still live", value.span);
                }
            };
            const auto& live = after[block.value][i];
            for (std::size_t j = 0; j < state.size(); ++j) check(state[j], live.places[j]);
            for (std::size_t j = 0; j < f.values.size(); ++j)
                if (j != site->value) check(flow.values[j], live.values[j]);
        }
    }
}

void analyze_slices(const Tir& tir, Analysis& analysis, OwnershipReplay replay) {
    for (const auto& f : tir.functions) {
        if (f.foreign || !replay.active(f.id.value)) continue;
        auto& facts = analysis.functions[f.id.value];
        if (!facts.managed_identity) continue;
        const auto& flow = facts.managed_identity->flow;
        std::set<std::size_t> parameters;
        auto validate = [&](ValueId id, bool receiver) {
            const auto& value = f.values[id.value];
            if (!tir.types.contains_slice(value.type)) return;
            for (const auto& [path, roots] : flow.values[id.value]) {
                if (tir.types.get(managed::leaf_type(tir.types, value.type, path)).kind != TypeKind::Slice) continue;
                for (const auto& root : roots) {
                    const bool forwarded = tir.types.get(root.kind).kind == TypeKind::Slice;
                    const bool storage = tir.types.is_view_storage(root.kind) && !tir.types.restricted_vector(root.kind);
                    if (!container_rules::returns_view[root.input][forwarded][storage])
                        throw DiagnosticError(DiagnosticKind::Semantic,
                            "cannot return a Slice borrowing a function-local array, local allocation or restricted storage", value.span);
                    if (!receiver) parameters.insert(root.index);
                }
            }
        };
        for (auto block : analyze_control_flow(f).order)
            if (const auto* result = std::get_if<TirReturn>(&f.blocks[block.value].terminator)) {
                if (result->value) validate(*result->value, false);
                if (result->receiver) validate(*result->receiver, true);
            }
        facts.slice_return_parameters.assign(parameters.begin(), parameters.end());
    }
}
}
