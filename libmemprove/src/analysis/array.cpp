#include "analysis/memory.hpp"
#include <algorithm>
#include <functional>
#include <set>

namespace taipan {
namespace {
using Origins = std::set<std::size_t>;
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

void analyze_array_backings(const Tir& tir, Analysis& analysis) {
    auto array = [&](TypeId type) { return tir.types.get(type).kind == TypeKind::Array; };
    for (const auto& function : tir.functions) {
        if (function.foreign) continue;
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
        bool changed;
        do {
            changed = false;
            for (const auto block : flow.order) {
                auto state = block == function.entry ? entry : State(pc);
                if (block != function.entry) for (const auto predecessor : flow.predecessors[block.value])
                    for (std::size_t i = 0; i < pc; ++i) merge(state[i], outgoing[predecessor.value][i]);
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
    }
}
}
