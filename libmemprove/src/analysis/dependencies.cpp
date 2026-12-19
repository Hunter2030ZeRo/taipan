#include "analysis/dependencies.hpp"

#include <algorithm>

namespace taipan {
namespace {
using Edges = std::vector<std::vector<std::size_t>>;

// Iterative Kosaraju, starting on the reversed graph. A long call chain
// must not consume a compiler stack frame for every source function.
std::vector<std::size_t> finish_order(const Edges& callers) {
    std::vector<bool> visited(callers.size());
    std::vector<std::size_t> order;
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    for (std::size_t root = 0; root < callers.size(); ++root) {
        if (visited[root]) continue;
        visited[root] = true;
        stack.emplace_back(root, 0);
        while (!stack.empty()) {
            auto& [id, next] = stack.back();
            if (next == callers[id].size()) {
                order.push_back(id);
                stack.pop_back();
                continue;
            }
            const auto caller = callers[id][next++];
            if (!visited[caller]) {
                visited[caller] = true;
                stack.emplace_back(caller, 0);
            }
        }
    }
    std::ranges::reverse(order);
    return order;
}
}

std::vector<OwnershipGroup> ownership_groups(const Tir& tir) {
    const auto count = tir.functions.size();
    Edges calls(count), callers(count);
    std::vector<std::set<TypeId>> subjects(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& f = tir.functions[i];
        auto depend = [&](AstFunctionId callee) {
            calls[i].push_back(callee.value);
            callers.at(callee.value).push_back(i);
        };
        // Follow nested fields, element types, function results and hidden
        // resource release calls. A TypeId alone does not identify a layout.
        std::vector<TypeId> pending;
        auto include = [&](TypeId type) {
            if (subjects[i].insert(type).second) pending.push_back(type);
        };
        include(f.return_type);
        for (auto parameter : f.parameters) include(parameter);
        for (const auto& place : f.places) include(place.type);
        for (const auto& value : f.values) {
            include(value.type);
            if (const auto* call = std::get_if<TirCall>(&value.kind)) depend(call->function);
            if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) depend(task->function);
            if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && op->type_argument)
                include(*op->type_argument);
        }
        while (!pending.empty()) {
            const auto& type = tir.types.get(pending.back());
            pending.pop_back();
            for (auto child : type.parameters) include(child);
            if (type.result) include(*type.result);
            if (type.releaser) {
                depend(*type.releaser);
                include(tir.types.void_type());
            }
        }
    }
    std::vector<OwnershipGroup> groups;
    std::vector<std::size_t> component(count, count);
    for (auto root : finish_order(callers)) {
        if (component[root] != count) continue;
        const auto index = groups.size();
        auto& group = groups.emplace_back();
        std::set<TypeId> types;
        std::set<AstFunctionId> references;
        component[root] = index;
        group.members.push_back(root);
        for (std::size_t j = 0; j < group.members.size(); ++j) {
            const auto id = group.members[j];
            types.merge(subjects[id]);
            references.insert(tir.functions[id].id);
            for (auto callee : calls[id]) {
                references.insert(tir.functions[callee].id);
                if (component[callee] == count) {
                    component[callee] = index;
                    group.members.push_back(callee);
                } else if (component[callee] != index) {
                    group.dependencies.insert(component[callee]);
                    group.managed |= groups[component[callee]].managed;
                }
            }
        }
        std::ranges::sort(group.members);
        group.types.assign(types.begin(), types.end());
        group.references.assign(references.begin(), references.end());
        for (auto type : group.types) {
            const auto& t = tir.types.get(type);
            if (tir.types.is_storage(type) || tir.types.is_lock(type) || t.resource || t.kind == TypeKind::String ||
                t.kind == TypeKind::Task || t.kind == TypeKind::Executor ||
                t.kind == TypeKind::Struct || t.kind == TypeKind::Slice || t.kind == TypeKind::Pointer) {
                group.managed = true;
                break;
            }
        }
    }
    return groups;
}
}
