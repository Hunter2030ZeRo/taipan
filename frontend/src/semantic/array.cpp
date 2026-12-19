#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/array.h"
#include "taipan/support/slice.h"
#include <bit>

namespace taipan {
void Semantic::array_element_type(TypeId element, Span span) const {
    if (element == model_.types.buffer()) return;
    const auto kind = model_.types.get(element).kind;
    if (!model_.types.is_numeric(element) && element != model_.types.boolean() && element != model_.types.character()
        && kind != TypeKind::Struct && kind != TypeKind::Array)
        throw DiagnosticError(DiagnosticKind::Semantic, "Array elements currently require numbers, bool, char, value structs or nested arrays", span);
    if (!model_.types.is_copy_value(element) || model_.types.contains_slice(element))
        throw DiagnosticError(DiagnosticKind::Semantic, "Array elements containing managed fields are not supported", span);
}

TypeId Semantic::array_literal_type(const AstArrayExpr& array, Span span) {
    if (array.elements.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "empty array literal requires an Array element type context", span);
    std::optional<TypeId> element;
    for (const auto value : array.elements) if (const auto known = known_type(value)) { element = *known; break; }
    if (!element) {
        for (const auto value : array.elements)
            if (const auto* nested = std::get_if<AstArrayExpr>(&ast_.expr(value).kind)) {
                element = array_literal_type(*nested, ast_.expr(value).span);
                break;
            }
        if (!element) {
            element = model_.types.i64();
            for (const auto value : array.elements) if (literal_context(value) == model_.types.f64()) element = model_.types.f64();
        }
    }
    array_element_type(*element, span);
    return model_.types.array_type(*element, array.elements.size());
}

void Semantic::array_index(AstExprId object, AstExprId index) {
    const auto array = expression(object, known_type(object));
    if (model_.types.get(array).kind != TypeKind::Array && model_.types.get(array).kind != TypeKind::Slice && !model_.types.is_vec(array))
        throw DiagnosticError(DiagnosticKind::Semantic, "array indexing requires an Array value", ast_.expr(object).span);
    const auto index_type = known_type(index).value_or(model_.types.i64());
    if (!model_.types.is_integer(index_type) || literal_context(index) == model_.types.f64())
        throw DiagnosticError(DiagnosticKind::Semantic, "array index requires an integer", ast_.expr(index).span);
    expression(index, index_type);
    const auto length = sequence_length(object);
    if (const auto constant = constant_integer(index); constant && length) {
        std::uint64_t normalized;
        if (!taipan_array_index(constant->bits, model_.types.integer_width(index_type), model_.types.integer_signed(index_type),
            *length, &normalized))
            throw DiagnosticError(DiagnosticKind::Semantic, model_.types.get(array).kind == TypeKind::Slice ? "slice index out of bounds" : "array index out of bounds", ast_.expr(index).span);
    }
    check_runtime_symbols(ast_.expr(index).span);
}

std::optional<std::uint64_t> Semantic::sequence_length(AstExprId id) const {
    const auto found = model_.expressions.find(id);
    if (found == model_.expressions.end()) return {};
    const auto& type = model_.types.get(found->second.type);
    if (type.kind == TypeKind::Array) return type.array_length;
    if (type.kind != TypeKind::Slice) return {};
    if (found->second.symbol) {
        if (const auto initial = constant_initializers_.find(*found->second.symbol); initial != constant_initializers_.end())
            return sequence_length(initial->second);
    }
    if (const auto* slice = std::get_if<AstSliceExpr>(&ast_.expr(id).kind)) {
        const auto length = sequence_length(slice->object);
        if (!length) return {};
        std::int64_t bounds[]{0, 0, 1};
        unsigned flags = 0, i = 0;
        for (const auto part : {slice->start, slice->stop, slice->step}) {
            if (part) {
                const auto constant = constant_integer(*part);
                if (!constant) return {};
                bounds[i] = std::bit_cast<std::int64_t>(constant->bits);
                flags |= 1U << i;
            }
            ++i;
        }
        taipan_slice_bounds result;
        if (taipan_slice_normalize(&result, static_cast<std::int64_t>(*length), bounds[0], bounds[1], bounds[2], flags))
            return static_cast<std::uint64_t>(result.length);
    }
    return {};
}

void Semantic::indexed_assignment(AstStmtId id, AstExprId target) {
    ArrayAssignmentInfo info;
    std::function<void(AstExprId)> project = [&](AstExprId value) {
        const auto& expression = ast_.expr(value);
        const auto& type = model_.expressions.at(value);
        if (type.symbol) { info.root = value; return; }
        if (const auto* field = std::get_if<AstMemberExpr>(&expression.kind); field && type.field) {
            project(field->object);
            info.projections.push_back({{}, *type.field, type.type, expression.span});
        } else if (const auto* index = std::get_if<AstIndexExpr>(&expression.kind)) {
            if (model_.types.get(model_.expressions.at(index->object).type).kind == TypeKind::Slice)
                throw DiagnosticError(DiagnosticKind::Semantic, "Slice is read-only; its elements cannot be reassigned", expression.span);
            if (model_.types.is_vec(model_.expressions.at(index->object).type)
                && model_.types.get(type.type).kind == TypeKind::Struct) {
                info.root = value;
                return;
            }
            if (model_.types.get(model_.expressions.at(index->object).type).kind != TypeKind::Array)
                throw DiagnosticError(DiagnosticKind::Semantic, "only Array elements can be reassigned; strings are immutable", expression.span);
            project(index->object);
            info.projections.push_back({index->index, 0, type.type, expression.span});
        } else throw DiagnosticError(DiagnosticKind::Semantic, "array assignment requires a local or parameter root", expression.span);
    };
    project(target);
    auto owner = info.root;
    while (const auto* index = std::get_if<AstIndexExpr>(&ast_.expr(owner).kind)) {
        if (!model_.types.is_vec(model_.expressions.at(index->object).type))
            throw DiagnosticError(DiagnosticKind::Semantic, "Slice is read-only; cannot mutate a nested element", ast_.expr(owner).span);
        owner = index->object;
    }
    const auto root = field_place(owner);
    if (!root) throw DiagnosticError(DiagnosticKind::Semantic, "array assignment requires stable storage", ast_.expr(target).span);
    if (read_guards_.contains(root->root))
        throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", ast_.expr(target).span);
    model_.field_assignments.emplace(id, *root);
    model_.array_assignments.emplace(id, std::move(info));
}
}
