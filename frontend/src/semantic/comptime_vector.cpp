#include "comptime_eval.hpp"
#include "taipan/semantic/prelude.hpp"
#include "taipan/support/slice.h"
#include <bit>

namespace taipan::ct {

Value Evaluator::vector_slice(Frame& frame, Value source, const AstSliceExpr& slice, Span span) {
    const auto bound = [&](AstExprId id) { return std::bit_cast<std::int64_t>(eval(frame, id, {"i64", span}).bits); };
    const auto start = slice.start ? bound(*slice.start) : 0;
    const auto stop = slice.stop ? bound(*slice.stop) : 0;
    const auto step = slice.step ? bound(*slice.step) : 1;
    const unsigned flags = (slice.start ? 1 : 0) | (slice.stop ? 2 : 0);
    taipan_slice_bounds bounds{};
    const bool bytes = source.type.name == "Buffer";
    const auto size = bytes ? source.text.size() : source.fields.size();
    if (!taipan_slice_normalize(&bounds, size, start, stop, step, flags))
        fail(span, "slice step must not be zero");
    // Store selected values, retaining the root revision for conflict checks.
    Value result{{"Slice", span, source.type.arguments}, source.bits};
    charge(span, bounds.length);
    result.fields.reserve(bounds.length);
    if (bytes) result.type.arguments.push_back({"u8", span});
    for (std::int64_t i = 0; i < bounds.length; ++i) {
        const auto slot = bounds.start + i * bounds.step;
        if (bytes) result.fields.push_back({{"u8", span}, static_cast<unsigned char>(source.text.at(slot))});
        else result.fields.push_back(std::move(source.fields.at(slot)));
    }
    return result;
}

bool Evaluator::follows(const Value& receiver, std::string_view protocol) const {
    if (!ast.generic_source())
        for (const auto& proto : ast.protocols()) if (proto.name == protocol) return false;
    const auto* record = structure(receiver.type.name);
    const auto& source = ast.generic_source() ? *ast.generic_source() : ast;
    if (record) for (const auto& attr : record->attributes) {
        if (attr.name != "follows") continue;
        for (auto id : attr.arguments) {
            if (const auto* app = std::get_if<AstTypeApplyExpr>(&source.expr(id).kind)) id = app->object;
            const auto* name = std::get_if<AstNameExpr>(&source.expr(id).kind);
            if (name && name->name == protocol) return true;
        }
    }
    return false;
}

void Evaluator::require_protocol(const Value& receiver, std::string_view protocol, Span span) const {
    if (!follows(receiver, protocol)) fail(span, "sequence operation requires @follows(" + std::string(protocol) + ")");
}

// The public Vec is represented by its one Storage field. Execute the same
// generic Taipan methods as ordinary records, with caller arguments evaluated
// before crossing into the library's expression arena.
Value Evaluator::standard_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    const auto& library = prelude::vector();
    const auto method_id = library.methods.find(member.name);
    if (method_id == library.methods.end()) fail(span, "unknown Vec method: " + member.name);
    const bool writes = library.writes(method_id->second);
    const auto& source = *library.module.ast.generic_source();
    Evaluator library_eval(source, *this);
    const auto& record = source.structure(AstStructId{1});
    const auto* method = library_eval.method(record, member.name);
    if (!method || record.generics.size() != 1) fail(span, "invalid std.vec template");
    const auto& target = *method;
    if (call.arguments.size() + 1 != target.parameters.size()) fail(span, "incorrect Vec method argument count");
    std::optional<Place> place;
    if (writes) place = begin_update(frame, member.object, "Vec", span);
    Value data;
    if (!place) data = eval(frame, member.object, {"auto", span}, Read::Projection);
    const auto type = place ? place->get().type : data.type;
    Frame params;
    params.parameters.emplace(record.generics.front().name, type.arguments.front());
    std::vector<std::optional<Value>> arguments;
    for (std::size_t i = 0; i < call.arguments.size(); ++i)
        arguments.push_back(eval(frame, call.arguments[i], resolve(params, target.parameters[i + 1].type)));
    if (place && frame.receivers.back().conflict) fail(span, "overlapping storage mutation");
    // Keep the receiver available while evaluating arguments such as v[0].
    // Once they are checked, transfer the evaluation payload without copying it.
    if (place) data = std::move(place->get());
    validate_storage(data, span);
    data.type.name = alloc::storage.symbol;
    Binding wrapper{Value{{record.name, span, type.arguments}, 0, {std::move(data)}}};
    auto receiver = std::move(wrapper.value);
    Value result;
    try {
        result = library_eval.dispatch(frame, receiver, member.name, call, span,
            place ? std::optional{Place{&wrapper, {}}} : std::nullopt, std::move(arguments));
    } catch (const DiagnosticError& error) {
        // Library expression offsets are not offsets into the user's file.
        throw DiagnosticError(error.kind, error.what(), span);
    }
    if (place) {
        frame.receivers.pop_back();
        auto& updated = (wrapper.written ? wrapper.value : receiver).fields.front();
        updated.type = type;
        place->get() = std::move(updated);
        if (wrapper.written) {
            mutate_storage(frame, *place, span, false);
            place->root->written = true;
        }
    }
    return result;
}

Value Evaluator::storage_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    const auto& name = member.name;
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "Storage methods require positional arguments");
    const bool argument = name == "initialize" || name == "reallocate";
    if (!argument && name != "capacity" && name != "take" && name != "release")
        fail(span, "unknown Storage method: " + name);
    if (call.arguments.size() != (argument ? 1u : 0u)) fail(span, "incorrect Storage method argument count");
    if (name == "capacity") {
        if (const auto place = destination(frame, member.object, false)) {
            const auto& data = place->get();
            validate_storage(data, span);
            return scalar_value({"i64", data.capacity}, span);
        }
        const auto value = eval(frame, member.object);
        return scalar_value({"i64", value.capacity}, span);
    }
    const auto place = begin_update(frame, member.object, alloc::storage.symbol, span);
    const auto type = place.get().type.arguments.front();
    std::optional<Value> input;
    if (argument) input = eval(frame, call.arguments.front(), name == "initialize" ? type : AstNamedType{"i64", span});
    finish_update(frame, place, span);
    auto& data = place.get();
    if (name == "reallocate") {
        const auto capacity = input->bits;
        if (capacity > INT64_MAX) fail(span, "Storage capacity cannot be negative");
        if (capacity < data.fields.size()) fail(span, "Storage capacity below initialized length");
        if (capacity > data.capacity) charge(span, capacity - data.capacity);
        data.capacity = capacity;
    } else if (name == "release") {
        data.fields.clear();
        data.capacity = 0;
    } else if (name == "initialize") {
        if (data.fields.size() >= data.capacity) fail(span, "no uninitialized Storage slot");
        detach(*input);
        data.fields.push_back(std::move(*input));
    } else {
        if (data.fields.empty()) fail(span, "cannot take from empty Storage or pop from empty Vec");
        auto result = std::move(data.fields.back());
        data.fields.pop_back();
        return result;
    }
    return {{"", span}};
}

} // namespace taipan::ct
