#pragma once

#include "ir/tir.hpp"
#include "taipan/semantic/prelude.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {

// Specialize the checked, representation-independent std.vec bodies at their
// use sites. The sole Storage field is the receiver's path, not an owned
// temporary. In particular rows[i].append(x) evaluates i and x once and
// retains no interior address across allocation or argument evaluation.
inline ValueId inline_vector_method(AstFunctionId method, const std::vector<ValueId>& path,
                                    const std::vector<ValueId>& arguments, TypeId element, Span span,
                                    TirFunction& caller, TypeStore& types, std::optional<BlockId>& current,
                                    std::uint32_t& next_symbol, auto& new_block, auto& emit, auto& pin_view) {
    const auto& library = prelude::vector();
    static const Tir module = lower_tir(library.module.ast, library.module.semantics);
    const auto& body = module.functions.at(method.value);
    const auto unsupported = [&] {
        return DiagnosticError(DiagnosticKind::Internal, "unsupported std.vec operation in " + body.name, span);
    };
    auto substitute = [&](TypeId type) {
        if (type == library.element) return element;
        if (type == module.types.i64()) return types.i64();
        if (type == module.types.boolean()) return types.boolean();
        if (type == module.types.void_type()) return types.void_type();
        if (module.types.get(type).kind == TypeKind::Slice) return types.slice_type(element);
        throw unsupported();
    };
    std::vector<PlaceId> locals(body.places.size());
    for (std::size_t i = 0; i < body.places.size(); ++i) {
        const auto& place = body.places[i];
        // Rebuild slice keeps in the caller's guard or lexical scope.
        if (place.parameter || module.types.is_element_storage(place.type)) continue;
        locals[i] = PlaceId{static_cast<std::uint32_t>(caller.places.size())};
        caller.places.push_back({SymbolId{next_symbol++}, substitute(place.type), {}, span});
    }
    std::vector<BlockId> blocks(body.blocks.size());
    for (const auto& block : body.blocks)
        blocks[block.id.value] = block.id == body.entry ? *current : new_block();
    std::vector<ValueId> values(body.values.size());
    auto remap = [&](ValueId id) { return values.at(id.value); };
    auto lower = [&](const TirValue& v) -> ValueId {
        if (const auto* read = std::get_if<TirRead>(&v.kind)) {
            const auto parameter = body.places.at(read->place.value).parameter;
            if (parameter) return *parameter ? arguments.at(*parameter - 1) : path.front();
            return emit(TirRead{locals.at(read->place.value)}, substitute(v.type), span);
        }
        if (const auto* field = std::get_if<TirField>(&v.kind)) {
            if (field->index || remap(field->object) != path.front()) throw unsupported();
            return path.front();
        }
        if (const auto* value = std::get_if<TirInteger>(&v.kind))
            return emit(*value, substitute(v.type), span);
        if (const auto* op = std::get_if<TirBinary>(&v.kind))
            return emit(TirBinary{op->op, remap(op->lhs), remap(op->rhs)}, substitute(v.type), span);
        if (const auto* call = std::get_if<TirBuiltinCall>(&v.kind)) {
            if (call->arguments.empty() || remap(call->arguments.front()) != path.front()) throw unsupported();
            auto args = path;
            for (std::size_t i = 1; i < call->arguments.size(); ++i) args.push_back(remap(call->arguments[i]));
            return emit(TirBuiltinCall{call->builtin, std::move(args)}, substitute(v.type), span);
        }
        if (const auto* slice = std::get_if<TirSlice>(&v.kind)) {
            if (remap(slice->object) != path.front() || slice->start || slice->stop || slice->step) throw unsupported();
            return emit(TirSlice{pin_view(path.front(), span), {}, {}, {}, {path.begin() + 1, path.end()}}, substitute(v.type), span);
        }
        throw unsupported();
    };
    std::optional<BlockId> exit;
    std::optional<ValueId> result;
    for (const auto& block : body.blocks) {
        current = blocks.at(block.id.value);
        for (const auto& instruction : block.instructions) {
            if (const auto* id = std::get_if<ValueId>(&instruction))
                values.at(id->value) = lower(body.values.at(id->value));
            else if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (module.types.is_element_storage(body.places.at(assign->place.value).type)) continue;
                caller.blocks.at(current->value).instructions.push_back(
                    TirAssign{locals.at(assign->place.value), remap(assign->value), span});
            } else throw unsupported();
        }
        auto& terminator = caller.blocks.at(current->value).terminator;
        if (const auto* jump = std::get_if<TirJump>(&block.terminator))
            terminator = TirJump{blocks.at(jump->target.value)};
        else if (const auto* branch = std::get_if<TirBranch>(&block.terminator))
            terminator = TirBranch{remap(branch->condition), blocks.at(branch->yes.value), blocks.at(branch->no.value)};
        else {
            const auto& returned = std::get<TirReturn>(block.terminator);
            if (exit || returned.receiver) throw unsupported();
            exit = current;
            if (returned.value) result = remap(*returned.value);
        }
    }
    if (!exit) throw unsupported();
    current = exit;
    if (result) return *result;
    const auto& instructions = caller.blocks.at(current->value).instructions;
    if (!instructions.empty()) {
        if (const auto* id = std::get_if<ValueId>(&instructions.back());
            id && caller.values.at(id->value).type == types.void_type()) return *id;
    }
    return emit(TirNone{}, types.none(), span);
}
}
