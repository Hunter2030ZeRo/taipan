#pragma once

#include "ir/tir.hpp"

namespace taipan::analysis_detail {
inline bool valid_task_join(const Tir& tir, const TirFunction& owner, TypeId type, const TirTaskJoin& join) {
    if (join.task.value >= owner.values.size() || join.handle.value >= owner.places.size()
        || !tir.types.is_task_result(type)) return false;
    const auto& site = owner.values[join.task.value];
    return owner.places[join.handle.value].type == site.type && std::holds_alternative<TirTaskCreate>(site.kind)
        && site.type.value < tir.types.size()
        && tir.types.get(site.type).kind == TypeKind::Task && tir.types.get(site.type).result == type;
}

// Shared by initial TIR validation and independent execution-plan replay.
// Actual writes through parameter aliases are checked by the managed pass.
inline bool valid_task_signature(const Tir& tir, const TirFunction& owner, TypeId type, const TirTaskCreate& task) {
    if (task.function.value >= tir.functions.size() || task.executor.value >= owner.values.size()
        || type.value >= tir.types.size()) return false;
    const auto& target = tir.functions[task.function.value];
    const auto& result = tir.types.get(type);
    if (target.foreign || target.mutates_receiver || !tir.types.is_task_result(target.return_type)
        || result.kind != TypeKind::Task || result.result != target.return_type
        || owner.values[task.executor.value].type != tir.types.executor()
        || target.parameters.size() != task.arguments.size() || target.parameter_access.size() != task.arguments.size())
        return false;
    for (std::size_t i = 0; i < task.arguments.size(); ++i) {
        const auto index = task.arguments[i].value;
        if (index >= owner.values.size() || owner.values[index].type != target.parameters[i]
            || !tir.types.is_task_capture(target.parameters[i])
            || target.parameter_access[i] == AccessMode::InOut || target.parameter_access[i] == AccessMode::Sink)
            return false;
    }
    return true;
}
}
