#include "comptime_eval.hpp"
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
    if (!taipan_slice_normalize(&bounds, source.fields.size(), start, stop, step, flags))
        fail(span, "slice step must not be zero");
    // Store selected values, retaining the root revision for conflict checks.
    Value result{{"Slice", span, source.type.arguments}, source.bits};
    charge(span, bounds.length);
    result.fields.reserve(bounds.length);
    for (std::int64_t i = 0; i < bounds.length; ++i)
        result.fields.push_back(std::move(source.fields.at(bounds.start + i * bounds.step)));
    return result;
}

bool Frame::aliases_vector(const Value& value) const {
    if (value.type.name != "Vec") return false;
    for (const auto& [name, local] : locals)
        if (local.value.type.name == "Vec" && local.value.bits == value.bits) return true;
    return false;
}

void Evaluator::mutate_vector(const Frame& frame, Binding& owner, Span span) {
    if (owner.vector_alias) fail(span, "cannot mutate a read-only Vec binding");
    auto& vector = owner.value;
    if (frame.borrowed_vectors.contains(vector.bits))
        fail(span, "cannot mutate a borrowed or iterated Vec during evaluation");
    if (!invalid_vectors_.insert(vector.bits).second)
        fail(span, "Vec alias conflicts with an earlier mutation");
    vector.bits = next_vector_++;
}

Value Evaluator::vector_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "Vec methods require positional arguments");
    const bool append = member.name == "append";
    if (!append && member.name != "pop") fail(span, "unknown Vec method: " + member.name);
    if (call.arguments.size() != (append ? 1u : 0u)) fail(span, "incorrect Vec method argument count");
    const auto place = destination(frame, member.object, true);
    if (!place || place->root->frozen || place->root->value.type.name != "Vec" || place->get().type.name != "Vec")
        fail(span, "Vec mutation requires a mutable local Vec binding");
    for (auto& active : frame.receivers)
        if (place->overlaps(active)) fail(span, "overlapping Vec mutation");
    place->root->written = true;
    if (append) {
        frame.receivers.push_back(*place);
        auto item = eval(frame, call.arguments.front(), place->get().type.arguments.front());
        if (frame.receivers.back().conflict) fail(span, "overlapping Vec mutation");
        frame.receivers.pop_back();
        charge(span);
        mutate_vector(frame, *place->root, span);
        place->get().fields.push_back(std::move(item));
        return {{"", span}};
    }
    auto& fields = place->get().fields;
    if (fields.empty()) fail(span, "pop from empty Vec");
    mutate_vector(frame, *place->root, span);
    auto result = std::move(fields.back());
    fields.pop_back();
    if (result.type.name == "Vec") result.bits = next_vector_++;
    return result;
}

} // namespace taipan::ct
