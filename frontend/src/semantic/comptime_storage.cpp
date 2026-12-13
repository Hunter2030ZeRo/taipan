#include "comptime_eval.hpp"

namespace taipan::ct {

bool Frame::aliases_storage(const Value& value) const {
    if (!storage(value.type.name)) return false;
    for (const auto& [name, local] : locals)
        if (storage(local.value.type.name) && local.value.bits == value.bits) return true;
    return false;
}

void Evaluator::mutate_storage(const Frame& frame, Binding& owner, Span span) {
    if (owner.storage_alias) fail(span, "cannot mutate a read-only storage binding");
    auto& revision = owner.value.bits;
    if (frame.borrowed_storage.contains(revision))
        fail(span, "cannot mutate borrowed or iterated storage during evaluation");
    if (!invalid_storage_.insert(revision).second)
        fail(span, "storage alias conflicts with an earlier mutation");
    revision = next_storage_++;
}

// Keep just the root and indices while arguments execute. Reacquire the
// element after checking for mutations that would invalidate this path.
Place Evaluator::begin_update(Frame& frame, AstExprId id, std::string_view type, Span span) {
    auto place = destination(frame, id, true);
    if (!place || place->root->frozen || !storage(place->root->value.type.name) || place->get().type.name != type)
        fail(span, "mutation requires a mutable local storage binding of type " + std::string(type));
    for (const auto& active : frame.receivers)
        if (place->overlaps(active)) fail(span, "overlapping storage mutation");
    frame.receivers.push_back(*place);
    return std::move(*place);
}

void Evaluator::finish_update(Frame& frame, const Place& place, Span span) {
    if (frame.receivers.back().conflict) fail(span, "overlapping storage mutation");
    frame.receivers.pop_back();
    mutate_storage(frame, *place.root, span);
    place.root->written = true;
}

void Evaluator::box_store(Frame& frame, const AstPointerAssignStmt& stmt, Span span) {
    const auto place = begin_update(frame, stmt.pointer, alloc::box.symbol, span);
    auto item = eval(frame, stmt.value, place.get().type.arguments.front());
    finish_update(frame, place, span);
    place.get().fields.front() = std::move(item);
}

// A scalar observation of a named sequence does not need a payload copy.
// Only use stable bindings here, never references to individual Vec slots.
const Value* Evaluator::named_sequence(const Frame& frame, AstExprId id) {
    const auto& expr = ast.expr(id);
    const auto* name = std::get_if<AstNameExpr>(&expr.kind);
    const auto* local = name ? lookup(frame, name->name) : nullptr;
    if (!local) return nullptr;
    const auto& type = local->value.type.name;
    if (type != "Buffer" && type != "Vec" && type != "Slice") return nullptr;
    charge(expr.span);
    if (invalid_storage_.contains(local->value.bits)) fail(expr.span, "storage alias or slice used after mutation");
    return &local->value;
}

Value Evaluator::buffer_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    const bool write = member.name == "write";
    const bool length = member.name == "length";
    if (!write && !length && member.name != "read") fail(span, "unknown Buffer method: " + member.name);
    if (call.arguments.size() != (write ? 2u : length ? 0u : 1u)) fail(span, "incorrect Buffer method argument count");
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "Buffer methods require positional arguments");

    if (!write) {
        std::optional<Value> temporary;
        const auto* source = named_sequence(frame, member.object);
        if (!source) source = &temporary.emplace(eval(frame, member.object, {"Buffer", span}, Read::Projection));
        if (length) return scalar_value({"i64", source->text.size()}, span);
        const auto revision = source->bits;
        const auto index = eval(frame, call.arguments.front(), {"i64", span}).bits;
        if (invalid_storage_.contains(revision)) fail(span, "Buffer modified during indexing");
        if (index >= source->text.size()) fail(span, "Buffer index out of bounds");
        return scalar_value({"u32", static_cast<unsigned char>(source->text[index])}, span);
    }

    const auto place = begin_update(frame, member.object, "Buffer", span);
    const auto index = eval(frame, call.arguments[0], {"i64", span}).bits;
    const auto byte = eval(frame, call.arguments[1], {"u32", span}).bits;
    finish_update(frame, place, span);
    auto& bytes = place.get().text;
    if (index >= bytes.size()) fail(span, "Buffer index out of bounds");
    if (byte > 255) fail(span, "Buffer byte value must be between 0 and 255");
    bytes[index] = static_cast<char>(byte);
    return {{"", span}};
}

} // namespace taipan::ct
