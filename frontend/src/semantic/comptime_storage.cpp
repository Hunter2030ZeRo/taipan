#include "comptime_eval.hpp"

namespace taipan::ct {

namespace {
// Storage owns its elements. A record, on the other hand, can contain
// unrelated owners, and each field keeps its own revision and access.
void revisions(const Value& value, std::set<std::uint64_t>& ids, const Value* skip = nullptr,
               bool owners_only = false) {
    if (&value == skip) return;
    if (storage(value.type.name) || value.type.name == "Slice") {
        if (owners_only && (value.read_only || value.type.name == "Slice")) return;
        if (value.bits) ids.insert(value.bits);
    } else for (const auto& child : value.fields) revisions(child, ids, skip, owners_only);
}
}

void Frame::borrow(const Value& value) {
    revisions(value, borrowed_storage);
}

void Frame::borrow_shared(const Value& value, std::set<std::uint64_t>& seen) {
    std::set<std::uint64_t> ids;
    revisions(value, ids);
    for (const auto revision : ids)
        if (!seen.insert(revision).second) borrowed_storage.insert(revision);
}

void Frame::mark_aliases(Value& value, const Value* previous) const {
    if (!storage(value.type.name) && value.fields.empty()) return;
    std::set<std::uint64_t> owners;
    for (const auto& [name, local] : locals)
        if (local.value.type.name != "Slice") revisions(local.value, owners, previous);
    // Writing back self after changing field A must not demote the owner
    // of field B just because a local still reads B.
    if (previous) {
        std::set<std::uint64_t> retained;
        revisions(*previous, retained, nullptr, true);
        for (const auto id : retained) owners.erase(id);
    }
    const auto mark = [&](auto&& self, Value& field) -> void {
        if (storage(field.type.name)) field.read_only |= !owners.insert(field.bits).second;
        else if (field.type.name != "Slice") for (auto& child : field.fields) self(self, child);
    };
    mark(mark, value);
}

void Evaluator::detach(Value& value) {
    if (storage(value.type.name)) {
        value.bits = state.next_storage++;
        value.read_only = false;
    }
    if (value.type.name != "Slice")
        for (auto& child : value.fields) detach(child);
}

void Evaluator::validate_storage(const Value& value, Span span) const {
    if (storage(value.type.name) || value.type.name == "Slice") {
        if (state.invalid_storage.contains(value.bits)) fail(span, "storage alias or slice used after mutation");
    } else for (const auto& child : value.fields) validate_storage(child, span);
}

// Replacing a handle preserves its previous value. Editing through it
// invalidates views of that handle and of every enclosing indexed row.
void Evaluator::mutate_storage(const Frame& frame, const Place& place, Span span, bool include_leaf) {
    auto* value = &place.root->value;
    for (std::size_t i = 0; ; ++i) {
        if (i == place.fields.size() && !include_leaf) break;
        if (value->type.name == "Slice") fail(span, "Slice is read-only");
        if (storage(value->type.name)) {
            if (value->read_only) fail(span, "cannot mutate a read-only storage binding");
            if (frame.borrowed_storage.contains(value->bits))
                fail(span, "cannot mutate borrowed or iterated storage during evaluation");
            if (!state.invalid_storage.emplace(value->bits, state.next_storage).second)
                fail(span, "storage alias conflicts with an earlier mutation");
            value->bits = state.next_storage++;
        }
        if (i == place.fields.size()) break;
        value = &value->fields.at(place.fields[i]);
    }
}

// Ordinary parameters are values. Only in-place edits to an incoming
// storage identity are visible to the caller, never local rebindings or
// assignments to independent fields. Follow the chain across helper calls.
void Evaluator::write_back(Frame& frame, const Place& place, Value& updated, Span span) {
    auto& original = place.get();
    if (storage(original.type.name)) {
        auto revision = original.bits;
        while (state.invalid_storage.contains(revision)) revision = state.invalid_storage.at(revision);
        if (revision == original.bits) return;
        if (updated.bits != revision || original.type.name != updated.type.name)
            fail(span, "cannot rebind a modified storage parameter during evaluation");
        for (auto& receiver : frame.receivers)
            if (place.overlaps(receiver)) receiver.conflict = true;
        place.root->written = true;
        original = std::move(updated);
    } else if (structure(original.type.name) || original.type.name == "Array") {
        auto child = place;
        for (std::size_t i = 0; i < original.fields.size(); ++i) {
            child.fields.push_back(i);
            write_back(frame, child, updated.fields.at(i), span);
            child.fields.pop_back();
        }
    }
}

// Keep just the root and indices while arguments execute. Reacquire the
// element after checking for mutations that would invalidate this path.
Place Evaluator::begin_update(Frame& frame, AstExprId id, std::string_view type, Span span) {
    auto place = destination(frame, id, true);
    if (!place || place->root->frozen || place->get().type.name != type)
        fail(span, "mutation requires a mutable local storage binding of type " + std::string(type));
    for (const auto& active : frame.receivers)
        if (place->overlaps(active)) fail(span, "overlapping storage mutation");
    frame.receivers.push_back(*place);
    return std::move(*place);
}

void Evaluator::finish_update(Frame& frame, const Place& place, Span span) {
    if (frame.receivers.back().conflict) fail(span, "overlapping storage mutation");
    frame.receivers.pop_back();
    mutate_storage(frame, place, span, true);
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
    if (type != "Buffer" && !sequence_storage(type) && type != "Slice") return nullptr;
    charge(expr.span);
    if (state.invalid_storage.contains(local->value.bits)) fail(expr.span, "storage alias or slice used after mutation");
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
        if (state.invalid_storage.contains(revision)) fail(span, "Buffer modified during indexing");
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
