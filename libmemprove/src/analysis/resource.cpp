#include "analysis/memory.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <set>

namespace taipan {
namespace {
using Roots = std::set<std::size_t>;
bool merge(Roots& target, const Roots& source) {
    const auto size = target.size(); target.insert(source.begin(), source.end()); return size != target.size();
}
bool overlap(const Roots& a, const Roots& b) {
    for (const auto root : a) if (b.contains(root)) return true;
    return false;
}
struct State { std::vector<Roots> roots, owners; bool operator==(const State&) const = default; };
struct Live { std::vector<bool> places, values; bool operator==(const Live&) const = default; };
std::vector<ValueId> operands(const TirValue& value) {
    return std::visit([](const auto& node) -> std::vector<ValueId> {
        using T = std::decay_t<decltype(node)>;
        if constexpr (std::is_same_v<T, TirTaskJoin>) return {node.task};
        else if constexpr (std::is_same_v<T, TirTaskCreate>) {
            auto result = node.arguments; result.push_back(node.executor); return result;
        } else if constexpr (std::is_same_v<T, TirExecutorCreate>)
            return node.workers ? std::vector<ValueId>{*node.workers} : std::vector<ValueId>{};
        else if constexpr (requires { node.arguments; }) return node.arguments;
        else if constexpr (requires { node.operand; }) return {node.operand};
        else if constexpr (std::is_same_v<T, TirBinary>) return {node.lhs, node.rhs};
        else if constexpr (std::is_same_v<T, TirField> || std::is_same_v<T, TirTag> || std::is_same_v<T, TirEnumField>) return {node.object};
        else if constexpr (std::is_same_v<T, TirUpdateField>) return {node.object, node.value};
        else if constexpr (std::is_same_v<T, TirLoad>) return {node.pointer};
        else if constexpr (std::is_same_v<T, TirReceiver>) return {node.call};
        else if constexpr (std::is_same_v<T, TirArray>) return node.elements;
        else if constexpr (std::is_same_v<T, TirArrayIndex> || std::is_same_v<T, TirSliceIndex>) return {node.object, node.index};
        else if constexpr (std::is_same_v<T, TirArrayUpdate>) return {node.object, node.index, node.value};
        else if constexpr (std::is_same_v<T, TirSlice>) {
            std::vector<ValueId> result{node.object};
            result.insert(result.end(), node.indices.begin(), node.indices.end());
            for (const auto part : {node.start, node.stop, node.step}) if (part) result.push_back(*part);
            return result;
        }
        return {};
    }, value.kind);
}

void analyze_resource(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis, TypeId resource) {
    const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
    if (function.return_type != resource
        && std::none_of(function.values.begin(), function.values.end(), [&](const auto& value) { return value.type == resource; })
        && std::none_of(function.places.begin(), function.places.end(), [&](const auto& place) { return place.type == resource; })) return;
    const auto pointer = [&](TypeId type) { return tir.types.get(type).kind == TypeKind::Pointer; };
    const bool releasing = tir.types.get(resource).releaser == function.id;
    const auto flow = analyze_control_flow(function);
    const State empty{std::vector<Roots>(pc), std::vector<Roots>(pc)};
    auto entry = empty;
    for (std::size_t i = 0; i < pc; ++i) if (function.places[i].type == resource && function.places[i].parameter) {
        entry.roots[i].insert(vc + *function.places[i].parameter);
        entry.owners[i].insert(i);
    }
    std::vector<State> incoming(bc, empty), outgoing(bc, empty);
    std::vector<Roots> roots(vc), owners(vc);
    bool changed;
    auto transfer = [&](BlockId block, State state) {
        for (const auto& instruction : function.blocks[block.value].instructions) {
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                state.roots[assign->place.value] = roots[assign->value.value];
                state.owners[assign->place.value] = owners[assign->value.value];
            } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                const auto& value = function.values[id->value];
                Roots result, owner;
                if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    result = state.roots[read->place.value];
                    owner = value.type == resource ? Roots{read->place.value} : state.owners[read->place.value];
                } else if (const auto* field = std::get_if<TirField>(&value.kind); field && pointer(value.type)) {
                    result = roots[field->object.value]; owner = owners[field->object.value];
                } else if (const auto* call = std::get_if<TirCall>(&value.kind); call && pointer(value.type)) {
                    const auto& callee = tir.functions.at(call->function.value);
                    for (std::size_t i = 0; i < call->arguments.size(); ++i) {
                        if (callee.foreign && !callee.foreign_contracts.empty() && callee.foreign_contracts[i].noescape) continue;
                        merge(result, roots[call->arguments[i].value]); merge(owner, owners[call->arguments[i].value]);
                    }
                } else if (value.type == resource) result.insert(id->value);
                changed |= merge(roots[id->value], result);
                changed |= merge(owners[id->value], owner);
            }
        }
        return state;
    };
    do {
        changed = false;
        for (const auto block : flow.order) {
            auto state = block == function.entry ? entry : empty;
            if (block != function.entry) for (const auto predecessor : flow.predecessors[block.value])
                for (std::size_t i = 0; i < pc; ++i) { merge(state.roots[i], outgoing[predecessor.value].roots[i]); merge(state.owners[i], outgoing[predecessor.value].owners[i]); }
            incoming[block.value] = state;
            state = transfer(block, std::move(state));
            changed |= state != outgoing[block.value]; outgoing[block.value] = std::move(state);
        }
    } while (changed);

    const Live dead{std::vector<bool>(pc), std::vector<bool>(vc)};
    std::vector<Live> live_in(bc, dead), live_out(bc, dead);
    std::vector<std::vector<Live>> after(bc);
    auto backwards = [&](BlockId block, Live live, bool record) {
        const auto& source = function.blocks[block.value];
        if (const auto* result = std::get_if<TirReturn>(&source.terminator)) {
            if (result->value) live.values[result->value->value] = true;
            if (result->receiver) live.values[result->receiver->value] = true;
        } else if (const auto* branch = std::get_if<TirBranch>(&source.terminator)) live.values[branch->condition.value] = true;
        if (record) after[block.value].resize(source.instructions.size());
        for (std::size_t i = source.instructions.size(); i-- > 0;) {
            if (record) after[block.value][i] = live;
            const auto& instruction = source.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                live.places[assign->place.value] = false; live.values[assign->value.value] = true;
            } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                live.values[store->pointer.value] = true; live.values[store->value.value] = true;
            } else {
                const auto id = std::get<ValueId>(instruction);
                live.values[id.value] = false;
                const auto& value = function.values[id.value];
                if (const auto* read = std::get_if<TirRead>(&value.kind)) live.places[read->place.value] = true;
                for (const auto operand : operands(value)) live.values[operand.value] = true;
            }
        }
        return live;
    };
    do {
        changed = false;
        for (auto it = flow.order.rbegin(); it != flow.order.rend(); ++it) {
            auto live = dead;
            for (const auto successor : flow.successors[it->value]) {
                for (std::size_t i = 0; i < pc; ++i) live.places[i] = live.places[i] || live_in[successor.value].places[i];
                for (std::size_t i = 0; i < vc; ++i) live.values[i] = live.values[i] || live_in[successor.value].values[i];
            }
            live_out[it->value] = live;
            live = backwards(*it, std::move(live), false);
            changed |= live != live_in[it->value]; live_in[it->value] = std::move(live);
        }
    } while (changed);
    for (const auto block : flow.order) {
        (void)backwards(block, live_out[block.value], true);
        auto state = incoming[block.value];
        const auto& source = function.blocks[block.value];
        for (std::size_t index = 0; index < source.instructions.size(); ++index) {
            const auto& instruction = source.instructions[index];
            auto mutate = [&](ValueId target) {
                if (releasing || roots[target.value].empty()) return;
                for (const auto origin : roots[target.value]) if (origin >= vc && function.parameter_access.at(origin - vc) != AccessMode::InOut)
                    throw DiagnosticError(DiagnosticKind::Semantic, "resource mutation exceeds its inferred access contract", function.values[target.value].span);
                const auto& live = after[block.value][index];
                const auto owner = owners[target.value].size() == 1 ? std::optional{*owners[target.value].begin()} : std::nullopt;
                for (std::size_t i = 0; i < pc; ++i)
                    if (live.places[i] && function.places[i].type == resource && owner != i && overlap(roots[target.value], state.roots[i]))
                        throw DiagnosticError(DiagnosticKind::Semantic, "resource mutation conflicts with a live read reference", function.values[target.value].span);
                for (std::size_t i = 0; i < vc; ++i)
                    if (live.values[i] && i != target.value && function.values[i].type == resource && overlap(roots[target.value], roots[i]))
                        throw DiagnosticError(DiagnosticKind::Semantic, "resource mutation conflicts with a live value", function.values[target.value].span);
                if (owner) analysis.places[*owner].mutability = BindingMutability::Mutable;
            };
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                state.roots[assign->place.value] = roots[assign->value.value];
                state.owners[assign->place.value] = owners[assign->value.value];
                if (function.places[assign->place.value].type == resource)
                    if (const auto* read = std::get_if<TirRead>(&function.values[assign->value.value].kind); read && read->place != assign->place)
                        analysis.places[assign->place.value].aliases.push_back(read->place);
            } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                mutate(store->pointer);
                if (!roots[store->value.value].empty()) throw DiagnosticError(DiagnosticKind::Semantic, "managed resource pointer cannot escape through an indirect store", store->span);
            } else {
                const auto id = std::get<ValueId>(instruction);
                const auto& value = function.values[id.value];
                if (const auto* construct = std::get_if<TirConstruct>(&value.kind))
                    for (const auto argument : construct->arguments) if (pointer(function.values[argument.value].type) && !roots[argument.value].empty())
                        throw DiagnosticError(DiagnosticKind::Semantic, "managed resource pointer requires an aggregate lifetime or ownership transfer contract", value.span);
                if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                    const auto& callee = tir.functions.at(call->function.value);
                    for (std::size_t i = 0; i < call->arguments.size(); ++i) {
                        const auto argument = call->arguments[i];
                        if (roots[argument.value].empty()) continue;
                        bool writes = false;
                        if (pointer(function.values[argument.value].type)) {
                            const auto contract = callee.foreign_contracts.empty() ? ForeignParameterContract{} : callee.foreign_contracts.at(i);
                            if (!releasing && (!callee.foreign || !contract.noescape))
                                throw DiagnosticError(DiagnosticKind::Semantic, "managed resource pointer requires a noescape external contract", value.span);
                            writes = contract.access != ForeignAccess::Read;
                        } else if (function.values[argument.value].type == resource)
                            writes = callee.parameter_access.at(i) == AccessMode::InOut;
                        if (!writes) continue;
                        mutate(argument);
                        for (std::size_t j = 0; j < call->arguments.size(); ++j) if (i != j && overlap(roots[argument.value], roots[call->arguments[j].value])
                            && function.values[call->arguments[j].value].type == resource)
                            throw DiagnosticError(DiagnosticKind::Semantic, "overlapping resource arguments during mutation", value.span);
                    }
                }
            }
        }
        if (const auto* result = std::get_if<TirReturn>(&source.terminator); result && result->value) {
            const auto& origin = roots[result->value->value];
            if (pointer(function.return_type) && !origin.empty())
                throw DiagnosticError(DiagnosticKind::Semantic, "managed resource pointer return awaits a lifetime dependency contract", function.values[result->value->value].span);
            // Managed return dependencies are solved by aggregate analysis.
        }
    }
}
}
void analyze_resources(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis) {
    for (std::size_t i = 0; i < tir.types.size(); ++i) {
        const TypeId type{static_cast<std::uint32_t>(i)};
        if (tir.types.get(type).resource) analyze_resource(tir, function, analysis, type);
    }
}
}
