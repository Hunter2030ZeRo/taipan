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

Value Evaluator::vector_method(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "Vec methods require positional arguments");
    const bool append = member.name == "append";
    if (!append && member.name != "pop") fail(span, "unknown Vec method: " + member.name);
    if (call.arguments.size() != (append ? 1u : 0u)) fail(span, "incorrect Vec method argument count");
    const auto place = begin_update(frame, member.object, "Vec", span);
    if (append) {
        auto item = eval(frame, call.arguments.front(), place.get().type.arguments.front());
        charge(span);
        finish_update(frame, place, span);
        place.get().fields.push_back(std::move(item));
        return {{"", span}};
    }
    finish_update(frame, place, span);
    auto& fields = place.get().fields;
    if (fields.empty()) fail(span, "pop from empty Vec");
    auto result = std::move(fields.back());
    fields.pop_back();
    if (storage(result.type.name)) result.bits = next_storage_++;
    return result;
}

} // namespace taipan::ct
