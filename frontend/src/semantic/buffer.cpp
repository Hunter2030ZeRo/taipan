#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/prelude.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/support/diagnostic.hpp"

#include <functional>

namespace taipan {

void Semantic::buffer_access() {
    // Direct indexed mutations belong to the outer handle. A row read as a
    // standalone value, in contrast, is independent of its source.
    auto vector_root = [&](AstExprId object, bool detached = false) {
        while (true) {
            if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(object).kind)) {
                object = member->object;
                continue;
            }
            const auto* index = std::get_if<AstIndexExpr>(&ast_.expr(object).kind);
            if (!index) break;
            const auto source = model_.expressions.at(index->object).type;
            if (model_.types.get(source).kind == TypeKind::Slice)
                throw DiagnosticError(DiagnosticKind::Semantic, "Slice is read-only; cannot mutate a nested element", ast_.expr(object).span);
            if (detached && model_.types.is_vec(source))
                throw DiagnosticError(DiagnosticKind::Semantic,
                    "mutating a detached row argument would discard the change; bind the row and store it back explicitly",
                    ast_.expr(object).span);
            object = index->object;
        }
        if (generics_ && generics_->computed_index(object))
            throw DiagnosticError(DiagnosticKind::Semantic,
                "computed index returns a value; bind the element and store it back explicitly", ast_.expr(object).span);
        if (ast_.expr(object).constant_type)
            throw DiagnosticError(DiagnosticKind::Semantic, "cannot modify a comptime binding", ast_.expr(object).span);
        return field_place(object);
    };
    // Apply the same rule to direct stores, nested Vec paths and inferred
    // writes through helper calls. Aliases are checked by libmemprove.
    auto mark_write = [&](FunctionInfo& function, const std::optional<FieldPlaceInfo>& place, AstExprId target) {
        if (!place) return false;
        if (read_guards_.contains(place->root))
            throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", ast_.expr(target).span);
        for (auto& parameter : function.parameters)
            if (parameter.symbol == place->root && model_.types.is_resource(parameter.type) && parameter.access != AccessMode::InOut) {
                parameter.access = AccessMode::InOut;
                return true;
            }
        return false;
    };
    std::vector<std::vector<AstExprId>> calls(model_.functions.size());
    for (auto& function : model_.functions) {
        for (auto& parameter : function.parameters)
            if (model_.types.is_storage(parameter.type)) parameter.access = AccessMode::Let;
        std::function<void(AstExprId)> expression = [&](AstExprId id) {
            const auto& kind = ast_.expr(id).kind;
            if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
                calls[function.id.value].push_back(id);
                if (model_.expressions.at(call->callee).receiver_call)
                    expression(std::get<AstMemberExpr>(ast_.expr(call->callee).kind).object);
                for (const auto arg : call->arguments) expression(arg);
            } else if (const auto* member = std::get_if<AstMemberExpr>(&kind)) expression(member->object);
            else if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) { expression(binary->lhs); expression(binary->rhs); }
            else if (const auto* negated = std::get_if<AstNotExpr>(&kind)) expression(negated->operand);
            else if (const auto* test = std::get_if<AstIsNoneExpr>(&kind)) expression(test->operand);
            else if (const auto* propagation = std::get_if<AstPropagateExpr>(&kind)) expression(propagation->operand);
            else if (const auto* pointer = std::get_if<AstAddressExpr>(&kind)) expression(pointer->operand);
            else if (const auto* pointer = std::get_if<AstDereferenceExpr>(&kind)) expression(pointer->operand);
            else if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) expression(unary->operand);
            else if (const auto* unary = std::get_if<AstBitNotExpr>(&kind)) expression(unary->operand);
            else if (const auto* index = std::get_if<AstIndexExpr>(&kind)) { expression(index->object); expression(index->index); }
            else if (const auto* array = std::get_if<AstArrayExpr>(&kind)) { for (const auto element : array->elements) expression(element); }
            else if (const auto* slice = std::get_if<AstSliceExpr>(&kind)) {
                expression(slice->object);
                for (const auto item : {slice->start, slice->stop, slice->step}) if (item) expression(*item);
            }
        };
        std::function<void(const std::vector<AstStmtId>&)> body = [&](const auto& statements) {
            for (const auto id : statements) {
                const auto& kind = ast_.stmt(id).kind;
                if (const auto* region = std::get_if<AstUnsafeStmt>(&kind)) body(region->body);
                else if (const auto* guard = std::get_if<AstWithStmt>(&kind)) { expression(guard->context); body(guard->body); }
                else if (const auto* store = std::get_if<AstPointerAssignStmt>(&kind)) {
                    expression(store->pointer);
                    expression(store->value);
                    if (model_.types.is_box(model_.expressions.at(store->pointer).type))
                        mark_write(function, vector_root(store->pointer), store->pointer);
                }
                else if (const auto* local = std::get_if<AstVariableStmt>(&kind)) expression(local->initializer);
                else if (const auto* assign = std::get_if<AstAssignStmt>(&kind)) expression(assign->value);
                else if (const auto* assign = std::get_if<AstFieldAssignStmt>(&kind)) {
                    expression(assign->target);
                    expression(assign->value);
                    const auto* index = std::get_if<AstIndexExpr>(&ast_.expr(assign->target).kind);
                    if (index && (model_.types.is_vec(model_.expressions.at(index->object).type)
                                  || model_.types.is_collection(model_.expressions.at(index->object).type)))
                        mark_write(function, vector_root(index->object), assign->target);
                }
                else if (const auto* stmt = std::get_if<AstExprStmt>(&kind)) expression(stmt->value);
                else if (const auto* returned = std::get_if<AstReturnStmt>(&kind)) { if (returned->value) expression(*returned->value); }
                else if (const auto* branch = std::get_if<AstIfStmt>(&kind)) { expression(branch->condition); body(branch->yes); body(branch->no); }
                else if (const auto* match = std::get_if<AstMatchStmt>(&kind)) {
                    expression(match->value);
                    for (const auto& arm : match->arms) body(arm.body);
                }
                else if (const auto* loop = std::get_if<AstWhileStmt>(&kind)) { expression(loop->condition); body(loop->body); body(loop->otherwise); }
                else if (const auto* loop = std::get_if<AstForStmt>(&kind)) {
                    if (model_.array_iterations.contains(loop->iterable)) expression(loop->iterable);
                    else for (const auto arg : model_.ranges.at(loop->iterable).arguments) expression(arg);
                    body(loop->body); body(loop->otherwise);
                }
            }
        };
        body(ast_.function(function.id).body);
    }
    bool changed;
    do {
        changed = false;
        for (auto& function : model_.functions) for (const auto id : calls[function.id.value]) {
            const auto& call = std::get<AstCallExpr>(ast_.expr(id).kind);
            const auto& callee = model_.expressions.at(call.callee);
            std::vector<AstExprId> arguments;
            if (callee.receiver_call) arguments.push_back(std::get<AstMemberExpr>(ast_.expr(call.callee).kind).object);
            arguments.insert(arguments.end(), call.arguments.begin(), call.arguments.end());
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const bool writes = callee.vector_method ? i == 0 && prelude::vector().writes(*callee.vector_method)
                    : callee.builtin && writes_storage(*callee.builtin) ? i == 0
                    : callee.function && model_.functions.at(callee.function->value).parameters.at(i).access == AccessMode::InOut;
                if (!writes) continue;
                const auto place = model_.types.is_resource(model_.expressions.at(arguments[i]).type)
                    ? vector_root(arguments[i], callee.function.has_value()) : field_place(arguments[i]);
                changed |= mark_write(function, place, arguments[i]);
            }
        }
    } while (changed);
    for (const auto& function : model_.functions) {
        const auto& parameters = ast_.function(function.id).parameters;
        for (std::size_t i = 0; i < parameters.size(); ++i)
            if (parameters[i].capture && function.parameters[i].access == AccessMode::InOut)
                throw DiagnosticError(DiagnosticKind::Semantic, "lambda captures are read-only", parameters[i].span);
    }
}

}
