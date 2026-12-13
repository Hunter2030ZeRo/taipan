#include "comptime_eval.hpp"
#include "taipan/support/slice.h"
#include "taipan/support/utf8.h"
#include <algorithm>
#include <bit>
#ifdef TAIPAN_COMPTIME_ICU
#include <memory>
#include <unicode/ucasemap.h>
#include <unicode/uchar.h>
#endif

namespace taipan::ct {
namespace {
Value string_result(std::string text, Span span) {
    return {{"str", span}, 0, {}, std::move(text)};
}

Value boolean(bool value, Span span) {
    return Evaluator::scalar_value({"bool", value}, span);
}

Value integer_result(std::int64_t value, Span span) {
    return Evaluator::scalar_value({"i64", static_cast<std::uint64_t>(value)}, span);
}

std::int32_t next(std::string_view text, std::size_t& offset, Span span) {
    std::uint32_t point;
    if (!taipan_utf8_next(text.data(), text.size(), &offset, &point)) fail(span, "invalid UTF-8 str");
    return static_cast<std::int32_t>(point);
}

// Include the trailing boundary. It is a valid position for an empty needle.
std::vector<std::size_t> boundaries(Evaluator& evaluator, std::string_view text, Span span) {
    evaluator.charge(span, text.size());
    std::vector<std::size_t> result{0};
    for (std::size_t offset = 0; offset < text.size();) {
        next(text, offset, span);
        result.push_back(offset);
    }
    return result;
}

#ifdef TAIPAN_COMPTIME_ICU
bool whitespace(UChar32 c) {
    return u_isUWhiteSpace(c) || (c >= 0x1c && c <= 0x1f);
}

bool predicate(std::string_view text, std::string_view name, Span span) {
    const auto all = [&](auto test, bool empty = false) {
        if (text.empty()) return empty;
        for (std::size_t offset = 0; offset < text.size();)
            if (!test(next(text, offset, span))) return false;
        return true;
    };
    const auto numeric = [](UChar32 c) { return u_getIntPropertyValue(c, UCHAR_NUMERIC_TYPE); };
    if (name == "isalpha") return all(u_isalpha);
    if (name == "isalnum") return all([&](UChar32 c) { return u_isalpha(c) || numeric(c) != U_NT_NONE; });
    if (name == "isdecimal") return all([&](UChar32 c) { return numeric(c) == U_NT_DECIMAL; });
    if (name == "isdigit") return all([&](UChar32 c) {
        const auto kind = numeric(c);
        return kind == U_NT_DECIMAL || kind == U_NT_DIGIT;
    });
    if (name == "isnumeric") return all([&](UChar32 c) { return numeric(c) != U_NT_NONE; });
    if (name == "isspace") return all(whitespace);
    if (name == "isprintable") return all([](UChar32 c) {
        return c == ' ' || !(U_GET_GC_MASK(c) & (U_GC_C_MASK | U_GC_Z_MASK));
    }, true);
    if (name == "islower" || name == "isupper" || name == "istitle") {
        bool saw_case = false, previous_cased = false;
        for (std::size_t offset = 0; offset < text.size();) {
            const auto c = next(text, offset, span);
            if (!u_hasBinaryProperty(c, UCHAR_CASED)) {
                previous_cased = false;
                continue;
            }
            if (name == "islower" && !u_isULowercase(c)) return false;
            if (name == "isupper" && !u_isUUppercase(c)) return false;
            if (name == "istitle" && (previous_cased ? !u_isULowercase(c) : !(u_isUUppercase(c) || u_istitle(c))))
                return false;
            previous_cased = saw_case = true;
        }
        return saw_case;
    }
    fail(span, "unknown str method: " + std::string(name));
}

Value map_case(Evaluator& evaluator, std::string_view text, std::string_view name, Span span) {
    // Match the runtime's root locale. Explicit lengths preserve embedded NULs.
    UErrorCode error = U_ZERO_ERROR;
    std::unique_ptr<UCaseMap, decltype(&ucasemap_close)> map(ucasemap_open("", U_FOLD_CASE_DEFAULT, &error), ucasemap_close);
    if (U_FAILURE(error)) fail(span, "Unicode case map initialization failed");
    const auto op = name == "upper" ? ucasemap_utf8ToUpper : name == "lower" ? ucasemap_utf8ToLower : ucasemap_utf8FoldCase;
    const auto length = static_cast<std::int32_t>(text.size());
    const auto size = op(map.get(), nullptr, 0, text.data(), length, &error);
    if (error != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(error)) fail(span, "Unicode case conversion failed");
    evaluator.charge(span, size);
    std::string result(size, '\0');
    error = U_ZERO_ERROR;
    op(map.get(), result.data(), size, text.data(), length, &error);
    if (U_FAILURE(error)) fail(span, "Unicode case conversion failed");
    return string_result(std::move(result), span);
}
#endif

Value strip(std::string_view text, std::string_view name, auto trim, Span span) {
    std::size_t begin = 0, end = 0;
    for (std::size_t offset = 0; offset < text.size();) {
        const auto point = next(text, offset, span);
        if (!trim(point)) end = offset;
        else if (name != "rstrip" && !end) begin = offset;
    }
    if (name == "lstrip") end = text.size();
    return string_result(std::string(text.substr(begin, std::max(begin, end) - begin)), span);
}

bool matches(Evaluator& evaluator, std::string_view text, std::string_view needle, Span span) {
    if (needle.size() > text.size()) return false;
    // Repeated long prefix comparisons must also consume the evaluation budget.
    evaluator.charge(span, needle.size());
    return text.starts_with(needle);
}

Value search(Evaluator& evaluator, std::string_view text, std::string_view name, std::string_view needle,
             std::int64_t start, std::int64_t stop, Span span) {
    const auto offsets = boundaries(evaluator, text, span);
    const auto length = static_cast<std::int64_t>(offsets.size() - 1);
    const auto first = taipan_slice_bound(start, length, 0);
    const auto last = taipan_slice_bound(stop, length, 0);
    // Unlike slicing, starting beyond the end rejects even an empty needle.
    const bool valid = start <= length && first <= last;
    if (name == "startswith" || name == "endswith") {
        if (!valid) return boolean(false, span);
        const auto window = text.substr(offsets[first], offsets[last] - offsets[first]);
        return boolean(name == "startswith" ? window.starts_with(needle) : window.ends_with(needle), span);
    }
    std::int64_t result = name == "count" ? 0 : -1;
    std::size_t consumed = 0;
    for (auto i = first; valid && i <= last; ++i) {
        if (offsets[i] < consumed) continue;
        if (!matches(evaluator, text.substr(offsets[i], offsets[last] - offsets[i]), needle, span)) continue;
        if (name == "count") {
            ++result;
            consumed = offsets[i] + needle.size();
        } else {
            result = i;
            if (name == "find") break;
        }
    }
    return integer_result(result, span);
}

Value replace(Evaluator& evaluator, std::string_view text, std::string_view needle, std::string_view replacement,
              std::int64_t limit, Span span) {
    std::string result;
    for (std::size_t offset = 0;;) {
        if (limit && matches(evaluator, text.substr(offset), needle, span)) {
            evaluator.charge(span, replacement.size());
            result += replacement;
            if (limit > 0) --limit;
            if (!needle.empty()) {
                offset += needle.size();
                continue;
            }
        }
        // An empty needle inserts at each boundary, including the final one.
        if (offset == text.size()) break;
        const auto begin = offset;
        next(text, offset, span);
        result += text.substr(begin, offset - begin);
    }
    return string_result(std::move(result), span);
}

void append_part(Evaluator& evaluator, Value& result, std::string_view part, Span span) {
    // Empty fields consume work too, e.g. a long run of explicit separators.
    evaluator.charge(span, 1 + part.size());
    result.fields.push_back(string_result(std::string(part), span));
}

Value split(Evaluator& evaluator, std::string_view text, const std::optional<std::string>& sep,
            std::int64_t limit, bool reverse, Span span) {
    Value result{{"Vec", span, {{"str", span}}}};
    // Offsets count bytes from the chosen end, so right splits handle
    // overlapping separators without reversing the UTF-8 text.
    const auto append = [&](std::size_t start, std::size_t end) {
        const auto pos = reverse ? text.size() - end : start;
        append_part(evaluator, result, text.substr(pos, end - start), span);
    };
    if (sep) {
        if (sep->empty()) fail(span, "empty separator");
        evaluator.charge(span, text.size());
        std::size_t start = 0;
        for (std::size_t offset = 0; limit && sep->size() <= text.size() - offset;) {
            const auto pos = reverse ? text.size() - offset - sep->size() : offset;
            if (!matches(evaluator, text.substr(pos), *sep, span)) {
                ++offset;
                continue;
            }
            append(start, offset);
            offset += sep->size();
            start = offset;
            if (limit > 0) --limit;
        }
        append(start, text.size());
    } else {
#ifdef TAIPAN_COMPTIME_ICU
        const auto offsets = boundaries(evaluator, text, span);
        std::optional<std::size_t> start;
        for (std::size_t step = 0; step + 1 < offsets.size(); ++step) {
            const auto i = reverse ? offsets.size() - 2 - step : step;
            const auto before = reverse ? text.size() - offsets[i + 1] : offsets[i];
            auto pos = offsets[i];
            if (whitespace(next(text, pos, span))) {
                if (!start) continue;
                append(*start, before);
                start.reset();
                if (limit > 0) --limit;
            } else if (!start) {
                start = before;
                // Keep whitespace at the far end of an unsplit remainder.
                if (!limit) break;
            }
        }
        if (start) append(*start, text.size());
#else
        fail(span, "whitespace splitting requires ICU. Install ICU and rebuild the frontend");
#endif
    }
    if (reverse) std::ranges::reverse(result.fields);
    return result;
}

Value split_lines(Evaluator& evaluator, std::string_view text, bool keepends, Span span) {
    evaluator.charge(span, text.size());
    Value result{{"Vec", span, {{"str", span}}}};
    std::size_t start = 0;
    for (std::size_t offset = 0; offset < text.size();) {
        const auto before = offset;
        const auto point = next(text, offset, span);
        if ((point >= 0x0a && point <= 0x0d) || (point >= 0x1c && point <= 0x1e)
            || point == 0x85 || point == 0x2028 || point == 0x2029) {
            if (point == '\r' && offset < text.size() && text[offset] == '\n') ++offset;
            append_part(evaluator, result, text.substr(start, (keepends ? offset : before) - start), span);
            start = offset;
        }
    }
    if (start < text.size()) append_part(evaluator, result, text.substr(start), span);
    return result;
}

Value join(Evaluator& evaluator, std::string_view sep, const Value& parts, Span span) {
    const auto& type = parts.type;
    if ((type.name != "Vec" && type.name != "Slice") || type.arguments.size() != 1 ||
        type.arguments.front().name != "str" || type.arguments.front().pointers || type.pointers)
        fail(span, "join requires Vec[str] or Slice[str]");
    std::string text;
    for (std::size_t i = 0; i < parts.fields.size(); ++i) {
        const auto& part = parts.fields[i].text;
        evaluator.charge(span, 1 + part.size() + (i ? sep.size() : 0));
        if (i) text += sep;
        text += part;
    }
    return string_result(std::move(text), span);
}
} // namespace

Value Evaluator::text_value(std::string text, Span span) {
    auto result = string_result(std::move(text), span);
    text_length(result, span); // Validate UTF-8 on entry. All other operations preserve scalar boundaries.
    return result;
}

std::size_t Evaluator::text_length(const Value& value, Span span) {
    charge(span, value.text.size());
    std::size_t length = 0;
    for (std::size_t offset = 0; offset < value.text.size(); ++length) next(value.text, offset, span);
    return length;
}

Value Evaluator::text_binary(BinaryOp op, const Value& left, const Value& right, Span span) {
    if (op == BinaryOp::Multiply) {
        const auto& source = left.type.name == "str" ? left : right;
        const auto& times = left.type.name == "str" ? right : left;
        if (source.type.name != "str" || times.type.name != "i64") fail(span, "str repetition requires an i64 count");
        const auto count = std::bit_cast<std::int64_t>(times.bits);
        if (count <= 0 || source.text.empty()) return string_result({}, span);
        if (count > INT64_MAX / static_cast<std::int64_t>(source.text.size())) fail(span, "str size overflow");
        const auto size = source.text.size() * count;
        charge(span, size);
        std::string result;
        result.reserve(size);
        for (std::int64_t i = 0; i < count; ++i) result += source.text;
        return string_result(std::move(result), span);
    }
    if (left.type.name != "str" || right.type.name != "str") fail(span, "expected two str operands");
    if (op == BinaryOp::Add) {
        charge(span, left.text.size() + right.text.size());
        return string_result(left.text + right.text, span);
    }
    charge(span, std::min(left.text.size(), right.text.size()));
    const auto order = left.text.compare(right.text);
    switch (op) {
    case BinaryOp::Less: return boolean(order < 0, span);
    case BinaryOp::Greater: return boolean(order > 0, span);
    case BinaryOp::Equal: return boolean(order == 0, span);
    case BinaryOp::NotEqual: return boolean(order != 0, span);
    case BinaryOp::LessEqual: return boolean(order <= 0, span);
    case BinaryOp::GreaterEqual: return boolean(order >= 0, span);
    default: fail(span, "invalid operator for str");
    }
}

Value Evaluator::text_index(Frame& frame, const Value& value, AstExprId key, Span span) {
    auto index = std::bit_cast<std::int64_t>(eval(frame, key, {"i64", span}).bits);
    const auto offsets = boundaries(*this, value.text, span);
    const auto length = static_cast<std::int64_t>(offsets.size() - 1);
    if (index < 0) index += length;
    if (index < 0 || index >= length) fail(span, "str index out of bounds");
    return string_result(value.text.substr(offsets[index], offsets[index + 1] - offsets[index]), span);
}

Value Evaluator::text_slice(Frame& frame, const Value& value, const AstSliceExpr& slice, Span span) {
    const auto bound = [&](AstExprId id) { return std::bit_cast<std::int64_t>(eval(frame, id, {"i64", span}).bits); };
    const auto start = slice.start ? bound(*slice.start) : 0;
    const auto stop = slice.stop ? bound(*slice.stop) : 0;
    const auto step = slice.step ? bound(*slice.step) : 1;
    const unsigned flags = (slice.start ? 1 : 0) | (slice.stop ? 2 : 0);
    const auto offsets = boundaries(*this, value.text, span);
    taipan_slice_bounds bounds{};
    if (!taipan_slice_normalize(&bounds, offsets.size() - 1, start, stop, step, flags))
        fail(span, "str slice step must not be zero");
    std::string result;
    for (std::int64_t i = 0; i < bounds.length; ++i) {
        const auto index = bounds.start + i * bounds.step;
        result.append(value.text, offsets[index], offsets[index + 1] - offsets[index]);
    }
    return string_result(std::move(result), span);
}

Value Evaluator::text_method(Frame& frame, const Value& receiver, const std::string& name,
                             const AstCallExpr& call, Span span) {
    const auto count = call.arguments.size();
    const auto& text = receiver.text;
    const auto label = [&](std::size_t i) -> std::string_view {
        return call.argument_names.empty() ? std::string_view{} : call.argument_names[i];
    };
    if (name == "split" || name == "rsplit") {
        if (count > 2) fail(span, name + " takes up to two arguments");
        bool named = false, separator = false;
        std::optional<std::string> sep;
        std::optional<std::int64_t> limit;
        // Evaluate arguments in source order even for maxsplit=..., sep=....
        for (std::size_t i = 0; i < count; ++i) {
            const auto key = label(i);
            if (named && key.empty()) fail(span, "positional argument follows named argument");
            named |= !key.empty();
            if (!separator && (key == "sep" || (key.empty() && i == 0))) {
                auto value = eval(frame, call.arguments[i]);
                if (value.type.name == "str") sep = std::move(value.text);
                else if (value.type.name != "None") fail(span, name + " separator requires str or None");
                separator = true;
            } else if (!limit && (key == "maxsplit" || (key.empty() && i == 1))) {
                limit = std::bit_cast<std::int64_t>(eval(frame, call.arguments[i], {"i64", span}).bits);
            } else fail(span, "unknown or repeated " + name + " argument: " + std::string(key));
        }
        return split(*this, text, sep, limit.value_or(-1), name == "rsplit", span);
    }
    if (name == "splitlines") {
        if (count > 1 || (count && !label(0).empty() && label(0) != "keepends"))
            fail(span, "splitlines takes zero or one keepends argument");
        const bool keepends = count && eval(frame, call.arguments[0], {"bool", span}).bits;
        return split_lines(*this, text, keepends, span);
    }
    for (const auto& key : call.argument_names)
        if (!key.empty()) fail(span, "str methods require positional arguments");
    if (name == "join") {
        if (count != 1) fail(span, "join takes one argument");
        return join(*this, text, eval(frame, call.arguments[0]), span);
    }
    const auto string_arg = [&](std::size_t i) { return eval(frame, call.arguments[i], {"str", span}).text; };
    const auto integer_arg = [&](std::size_t i) {
        return std::bit_cast<std::int64_t>(eval(frame, call.arguments[i], {"i64", span}).bits);
    };
    if (name == "find" || name == "rfind" || name == "count" || name == "startswith" || name == "endswith") {
        if (!count || count > 3) fail(span, name + " takes one to three arguments");
        const auto needle = string_arg(0);
        const auto start = count > 1 ? integer_arg(1) : 0;
        const auto stop = count > 2 ? integer_arg(2) : INT64_MAX;
        return search(*this, text, name, needle, start, stop, span);
    }
    charge(span, text.size());
    if (name == "replace" || name == "remove") {
        if (name == "remove" && count != 1) fail(span, "remove takes one argument");
        if (name == "replace" && (count < 2 || count > 3)) fail(span, "replace takes two or three arguments");
        const auto needle = string_arg(0);
        const auto replacement = count > 1 ? string_arg(1) : std::string{};
        const auto limit = count > 2 ? integer_arg(2) : -1;
        return replace(*this, text, needle, replacement, limit, span);
    }
    const bool stripping = name == "strip" || name == "lstrip" || name == "rstrip";
    if (stripping && count) {
        if (count > 1) fail(span, name + " takes zero or one argument");
        const auto chars = string_arg(0);
        charge(span, chars.size());
        std::set<std::int32_t> points;
        for (std::size_t i = 0; i < chars.size();) points.insert(next(chars, i, span));
        return strip(text, name, [&](auto point) { return points.contains(point); }, span);
    }
    if (count) fail(span, name + " takes no arguments");
    if (name == "isascii")
        return boolean(std::ranges::all_of(text, [](unsigned char byte) { return byte <= 0x7f; }), span);
    const bool casing = name == "upper" || name == "lower" || name == "casefold";
#ifdef TAIPAN_COMPTIME_ICU
    if (stripping) return strip(text, name, whitespace, span);
    if (casing) return map_case(*this, text, name, span);
    return boolean(predicate(text, name, span), span);
#else
    if (stripping || casing || name == "isalpha" || name == "isalnum" || name == "isdecimal" ||
        name == "isdigit" || name == "isnumeric" || name == "isspace" || name == "isprintable" ||
        name == "islower" || name == "isupper" || name == "istitle")
        fail(span, "str." + name + " requires ICU. Install ICU and rebuild the frontend");
    fail(span, "unknown str method: " + name);
#endif
}
} // namespace taipan::ct
