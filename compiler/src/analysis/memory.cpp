#include "analysis/memory.hpp"

#include "taipan/support/diagnostic.hpp"

namespace taipan {

Analysis analyze_memory(const Tir& tir) {
    Analysis result;
    for (const auto& function : tir.functions) {
        FunctionAnalysis analysis;
        analysis.places.resize(function.places.size());
        const auto flow = analyze_control_flow(function);
        const auto place_count = function.places.size();
        analysis.blocks.resize(function.blocks.size());
        std::vector<bool> parameters(place_count);
        for (std::size_t i = 0; i < function.places.size(); ++i) {
            const auto& place = function.places[i];
            if (!tir.types.is_integer(place.type) && place.type != tir.types.boolean()) {
                throw DiagnosticError(DiagnosticKind::Semantic, "no proven memory plan for non-scalar place", place.span);
            }
            parameters[i] = place.parameter.has_value();
        }
        std::vector<std::vector<bool>> definitions(function.blocks.size(),
            std::vector<bool>(function.values.size()));
        std::vector<bool> seen(function.values.size());
        std::vector<std::vector<bool>> uses(function.blocks.size(), std::vector<bool>(place_count));
        std::vector<std::vector<bool>> writes(function.blocks.size(), std::vector<bool>(place_count));
        std::size_t position = 0;
        for (const auto block_id : flow.order) {
            const auto index = block_id.value;
            auto initialized = parameters;
            auto defined = std::vector<bool>(function.values.size());
            if (block_id != function.entry) {
                const auto& predecessors = flow.predecessors[index];
                initialized = analysis.blocks[predecessors.front().value].initialized_out;
                defined = definitions[predecessors.front().value];
                for (const auto predecessor : predecessors) {
                    for (std::size_t j = 0; j < place_count; ++j)
                        initialized[j] = initialized[j] && analysis.blocks[predecessor.value].initialized_out[j];
                    for (std::size_t j = 0; j < defined.size(); ++j)
                        defined[j] = defined[j] && definitions[predecessor.value][j];
                }
            }
            analysis.blocks[index].initialized_in = initialized;
            auto use = [&](ValueId id, Span span) -> const TirValue& {
                if (id.value >= defined.size() || !defined[id.value]) {
                    throw DiagnosticError(DiagnosticKind::Internal, "TIR value does not dominate use", span);
                }
                return function.values[id.value];
            };
            for (const auto& instruction : function.blocks[index].instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    const auto& place = function.places.at(assign->place.value);
                    if (use(assign->value, place.span).type != place.type) {
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR assignment type", place.span);
                    }
                    initialized.at(assign->place.value) = true;
                    writes[index].at(assign->place.value) = true;
                } else {
                    const auto id = std::get<ValueId>(instruction);
                    const auto& value = function.values.at(id.value);
                    if (seen.at(id.value)) {
                        throw DiagnosticError(DiagnosticKind::Internal, "duplicate TIR value definition", value.span);
                    }
                    if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                        if (!initialized.at(read->place.value)) {
                            throw DiagnosticError(DiagnosticKind::Semantic, "read of uninitialized place", value.span);
                        }
                        analysis.places.at(read->place.value).last_read = position;
                        if (!writes[index].at(read->place.value)) uses[index].at(read->place.value) = true;
                    }
                    if (const auto* binary = std::get_if<TirBinary>(&value.kind)) {
                        (void)use(binary->lhs, value.span);
                        (void)use(binary->rhs, value.span);
                    }
                    if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                        (void)tir.functions.at(call->function.value);
                        for (const auto argument : call->arguments) (void)use(argument, value.span);
                        analysis.effects.calls.push_back(call->function);
                    }
                    if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
                        for (const auto argument : call->arguments) (void)use(argument, value.span);
                        switch (call->builtin) {
                        case BuiltinId::Print:
                            analysis.effects.may_allocate = true;
                            break;
                        }
                    }
                    defined[id.value] = true;
                    seen[id.value] = true;
                }
                ++position;
            }
            const auto& terminator = function.blocks[index].terminator;
            if (const auto* returned = std::get_if<TirReturn>(&terminator)) {
                const bool returns_void = function.return_type == tir.types.void_type();
                if (returned->value.has_value() == returns_void
                    || (returned->value && use(*returned->value, {}).type != function.return_type)) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR return type", {});
                }
            } else if (const auto* branch = std::get_if<TirBranch>(&terminator)) {
                if (use(branch->condition, {}).type != tir.types.boolean()) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR branch condition", {});
                }
            }
            analysis.blocks[index].initialized_out = std::move(initialized);
            definitions[index] = std::move(defined);
        }
        for (auto it = flow.order.rbegin(); it != flow.order.rend(); ++it) {
            const auto index = it->value;
            auto& facts = analysis.blocks[index];
            facts.live_out.resize(place_count);
            for (const auto successor : flow.successors[index]) {
                for (std::size_t j = 0; j < place_count; ++j)
                    facts.live_out[j] = facts.live_out[j] || analysis.blocks[successor.value].live_in[j];
            }
            facts.live_in.resize(place_count);
            for (std::size_t j = 0; j < place_count; ++j)
                facts.live_in[j] = uses[index][j] || (facts.live_out[j] && !writes[index][j]);
        }
        result.functions.push_back(std::move(analysis));
    }
    bool changed;
    do {
        changed = false;
        for (auto& function : result.functions) {
            for (const auto callee : function.effects.calls) {
                const auto& effects = result.functions.at(callee.value).effects;
                const auto before = function.effects;
                function.effects.may_allocate |= effects.may_allocate;
                function.effects.may_suspend |= effects.may_suspend;
                function.effects.may_spawn |= effects.may_spawn;
                changed |= before.may_allocate != function.effects.may_allocate ||
                           before.may_suspend != function.effects.may_suspend ||
                           before.may_spawn != function.effects.may_spawn;
            }
        }
    } while (changed);
    return result;
}

MemoryPlan plan_memory(const Tir& tir, const Analysis& analysis) {
    MemoryPlan plan;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& facts = analysis.functions.at(i);
        if (function.no_alloc && facts.effects.may_allocate) {
            throw DiagnosticError(DiagnosticKind::Semantic, "@no_alloc function may allocate", {});
        }
        FunctionMemoryPlan memory;
        for (std::size_t j = 0; j < function.places.size(); ++j) {
            const auto& info = facts.places.at(j);
            if (info.escapes || !info.aliases.empty()) {
                throw DiagnosticError(DiagnosticKind::Semantic, "cannot prove register placement", function.places[j].span);
            }
            memory.places.push_back(Placement::Register);
        }
        plan.functions.push_back(std::move(memory));
    }
    return plan;
}

}
