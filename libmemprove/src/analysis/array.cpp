#include "analysis/memory.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <functional>
#include <set>

namespace taipan {
namespace {
using Origins = ArrayIdentityFacts::Origins;
using State = std::vector<Origins>;
bool merge(Origins& target, const Origins& source) {
    const auto before = target.size();
    target.insert(source.begin(), source.end());
    return before != target.size();
}

// A block in a cyclic SCC can initialize another dynamic instance of the same
// SSA version on each iteration. It retains the existing per-slice snapshots.
std::vector<bool> cyclic_blocks(const TirControlFlow& flow) {
    const auto count = flow.successors.size();
    std::vector<int> indices(count, -1), low(count);
    std::vector<bool> active(count), cyclic(count);
    std::vector<BlockId> stack;
    int next = 0;
    std::function<void(BlockId)> visit = [&](BlockId block) {
        indices[block.value] = low[block.value] = next++;
        stack.push_back(block);
        active[block.value] = true;
        for (const auto successor : flow.successors[block.value]) {
            if (indices[successor.value] == -1) {
                visit(successor);
                low[block.value] = std::min(low[block.value], low[successor.value]);
            } else if (active[successor.value]) low[block.value] = std::min(low[block.value], indices[successor.value]);
        }
        if (low[block.value] != indices[block.value]) return;
        std::vector<BlockId> component;
        for (;;) {
            const auto current = stack.back();
            stack.pop_back();
            active[current.value] = false;
            component.push_back(current);
            if (current == block) break;
        }
        const bool cycle = component.size() > 1 || std::find(flow.successors[block.value].begin(), flow.successors[block.value].end(), block) != flow.successors[block.value].end();
        for (const auto current : component) cyclic[current.value] = cycle;
    };
    for (const auto block : flow.order) if (indices[block.value] == -1) visit(block);
    return cyclic;
}
}

void analyze_array_backings(const Tir& tir, Analysis& analysis, OwnershipReplay replay) {
    auto array = [&](TypeId type) { return tir.types.get(type).kind == TypeKind::Array; };
    for (const auto& function : tir.functions) {
        if (function.foreign || !replay.active(function.id.value)) continue;
        auto& facts = analysis.functions[function.id.value];
        const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
        facts.array_backings.resize(vc);
        if (std::none_of(function.values.begin(), function.values.end(), [&](const auto& value) { return array(value.type); })) continue;
        const auto flow = analyze_control_flow(function);
        const auto cyclic = cyclic_blocks(flow);
        std::vector<bool> repeated(vc);
        for (const auto& block : function.blocks) for (const auto& instruction : block.instructions)
            if (const auto* id = std::get_if<ValueId>(&instruction)) repeated[id->value] = cyclic[block.id.value];
        State entry(pc);
        for (std::size_t i = 0; i < pc; ++i)
            if (array(function.places[i].type) && function.places[i].parameter) entry[i].insert(vc + *function.places[i].parameter);
        std::vector<State> outgoing(bc, State(pc));
        std::vector<Origins> values(vc);
        auto& incoming = facts.array_identity.incoming;
        incoming.resize(bc, State(pc));
        bool changed;
        do {
            changed = false;
            for (const auto block : flow.order) {
                auto state = block == function.entry ? entry : State(pc);
                if (block != function.entry) for (const auto predecessor : flow.predecessors[block.value])
                    for (std::size_t i = 0; i < pc; ++i) merge(state[i], outgoing[predecessor.value][i]);
                incoming[block.value] = state;
                for (const auto& instruction : function.blocks[block.value].instructions) {
                    if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                        if (array(function.places[assign->place.value].type)) state[assign->place.value] = values[assign->value.value];
                    } else if (const auto* id = std::get_if<ValueId>(&instruction); id && array(function.values[id->value].type)) {
                        Origins origin;
                        if (const auto* read = std::get_if<TirRead>(&function.values[id->value].kind); read && !facts.places[read->place.value].address_taken)
                            origin = state[read->place.value];
                        else origin.insert(id->value);
                        changed |= merge(values[id->value], origin);
                    }
                }
                changed |= state != outgoing[block.value];
                outgoing[block.value] = std::move(state);
            }
        } while (changed);
        for (std::size_t i = 0; i < vc; ++i) {
            if (!array(function.values[i].type)) continue;
            // A read after a join may denote several versions. Its own SSA read
            // is still stable when executed once, but it cannot merge aliases.
            const auto root = values[i].size() == 1 ? *values[i].begin() : i;
            if (root >= vc || !repeated[root]) facts.array_backings[i] = root;
        }
        facts.array_identity.values = std::move(values);
    }
}

bool verify_array_identities(const Tir& tir, const MemoryPlan& plan) {
    if (plan.functions.size() != tir.functions.size()) return false;
    const auto array = [&](TypeId id) { return tir.types.get(id).kind == TypeKind::Array; };
    const auto included = [](const Origins& a, const Origins& b) {
        return std::includes(b.begin(), b.end(), a.begin(), a.end());
    };
    for (std::size_t fi = 0; fi < tir.functions.size(); ++fi) {
        const auto& f = tir.functions[fi];
        const auto& memory = plan.functions[fi];
        const auto& cert = memory.array_identity;
        const auto vc = f.values.size(), pc = f.places.size(), bc = f.blocks.size();
        if (f.foreign) {
            if (!cert.values.empty() || !cert.incoming.empty() || !memory.array_backings.empty()) return false;
            continue;
        }
        if (memory.array_backings.size() != vc) return false;
        if (std::none_of(f.values.begin(), f.values.end(), [&](const auto& v) { return array(v.type); })) {
            if (!cert.values.empty() || !cert.incoming.empty()
                || std::any_of(memory.array_backings.begin(), memory.array_backings.end(), [](auto root) { return root.has_value(); })) return false;
            continue;
        }
        TirControlFlow cfg;
        try { cfg = analyze_control_flow(f); }
        catch (const DiagnosticError&) { return false; }
        if (cert.values.size() != vc || cert.incoming.size() != bc || memory.defined_in.size() != bc) return false;
        const auto cyclic = cyclic_blocks(cfg);
        std::vector<bool> repeated(vc), defined(vc), addressed(pc);
        for (const auto& block : f.blocks)
            for (const auto& instruction : block.instructions)
                if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    if (id->value >= vc || defined[id->value]) return false;
                    defined[id->value] = true;
                    repeated[id->value] = cyclic[block.id.value];
                    if (const auto* address = std::get_if<TirAddress>(&f.values[id->value].kind)) {
                        if (address->place.value >= pc) return false;
                        addressed[address->place.value] = true;
                    }
                }
        auto valid_root = [&](std::size_t root, TypeId expected) {
            if (root < vc) return defined[root] && f.values[root].type == expected;
            const auto parameter = root - vc;
            return parameter < f.parameters.size() && f.parameters[parameter] == expected;
        };
        auto valid_origins = [&](const Origins& origins, TypeId type) {
            if (!array(type)) return origins.empty();
            return std::all_of(origins.begin(), origins.end(), [&](auto root) { return valid_root(root, type); });
        };
        for (std::size_t i = 0; i < vc; ++i) {
            if (!valid_origins(cert.values[i], f.values[i].type)) return false;
            if (const auto root = memory.array_backings[i]) {
                if (!array(f.values[i].type) || !valid_root(*root, f.values[i].type)
                    || (*root < vc && repeated[*root])) return false;
                // A once-executed snapshot may use its own identity even at
                // a join. Sharing any other root requires singleton evidence.
                if (*root != i && cert.values[i] != Origins{*root}) return false;
            }
        }
        for (const auto& state : cert.incoming) {
            if (state.size() != pc) return false;
            for (std::size_t i = 0; i < pc; ++i)
                if (!valid_origins(state[i], f.places[i].type)) return false;
        }
        for (std::size_t i = 0; i < pc; ++i)
            if (array(f.places[i].type) && f.places[i].parameter
                && !cert.incoming[f.entry.value][i].contains(vc + *f.places[i].parameter)) return false;
        for (const auto& block : f.blocks) {
            auto state = cert.incoming[block.id.value];
            auto definitions = memory.defined_in[block.id.value];
            if (definitions.size() != vc) return false;
            for (const auto& instruction : block.instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    if (assign->place.value >= pc || assign->value.value >= vc) return false;
                    if (array(f.places[assign->place.value].type)) {
                        if (f.values[assign->value.value].type != f.places[assign->place.value].type) return false;
                        state[assign->place.value] = cert.values[assign->value.value];
                    }
                } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    const auto i = id->value;
                    if (array(f.values[i].type)) {
                        Origins origin{i};
                        if (const auto* read = std::get_if<TirRead>(&f.values[i].kind)) {
                            if (read->place.value >= pc || f.places[read->place.value].type != f.values[i].type) return false;
                            if (!addressed[read->place.value]) origin = state[read->place.value];
                        }
                        if (!included(origin, cert.values[i])) return false;
                        if (const auto root = memory.array_backings[i]; root && *root != i && *root < vc && !definitions[*root]) return false;
                    }
                    definitions[i] = true;
                }
            }
            for (auto successor : cfg.successors[block.id.value])
                for (std::size_t i = 0; i < pc; ++i)
                    if (!included(state[i], cert.incoming[successor.value][i])) return false;
        }
    }
    return true;
}
}
