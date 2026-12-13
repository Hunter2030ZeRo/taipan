#include "comptime_scalar.hpp"
#include "taipan/semantic/types.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/integer.h"
#include "taipan/support/utf8.h"
#include <charconv>

namespace taipan::ct {
namespace {
[[noreturn]] void fail(std::string message, Span span) {
    throw DiagnosticError(DiagnosticKind::Semantic, std::move(message), span);
}

// Resolve widths using the frontend's target types, never the host C++ types.
const TypeStore& types() {
    static const TypeStore builtins;
    return builtins;
}

struct Format { unsigned width; bool sign; };
Format format(std::string_view type, Span span) {
    const auto id = types().named_integer(type);
    if (!id) fail("expected an integer, got " + std::string(type), span);
    return {types().integer_width(*id), types().integer_signed(*id)};
}

std::uint64_t magnitude(const Scalar& value) {
    if (value.type == "char" || value.type == "bool") return value.bits;
    const auto [width, sign] = format(value.type, {});
    return taipan_integer_magnitude(value.bits, width, sign);
}

Scalar calculate(unsigned op, const Scalar& left, std::uint64_t right, Format type, Span span) {
    std::uint64_t bits{};
    const auto error = taipan_integer_calculate(op, left.bits, right, type.width, type.sign, &bits);
    if (error == TAIPAN_INT_ZERO) fail("integer division or modulo by zero", span);
    if (error) fail("integer result is out of range (overflow) for " + left.type, span);
    return {left.type, bits};
}
} // namespace

bool integer(std::string_view type) { return types().named_integer(type).has_value(); }
bool scalar(std::string_view type) { return type == "bool" || type == "char" || integer(type); }

bool negative(const Scalar& value) {
    if (value.type == "char" || value.type == "bool") return false;
    const auto [width, sign] = format(value.type, {});
    return taipan_integer_negative(value.bits, width, sign);
}

Scalar literal(std::string_view text, std::string_view type, Span span) {
    if (type == "bool") {
        if (text != "True" && text != "False") fail("expected True or False", span);
        return {"bool", text == "True"};
    }
    const bool minus = text.starts_with('-');
    if (minus) text.remove_prefix(1);
    std::uint64_t value{}, bits{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
        fail("integer literal out of range for " + std::string(type), span);
    if (type == "char") {
        if (minus || !taipan_unicode_scalar_valid(value)) fail("char requires a Unicode scalar value", span);
        return {"char", value};
    }
    const auto [width, sign] = format(type, span);
    if (taipan_integer_encode(value, minus, width, sign, &bits))
        fail("integer literal out of range for " + std::string(type), span);
    return {std::string(type), bits};
}

std::string spelling(const Scalar& value) {
    if (value.type == "bool") return value.bits ? "True" : "False";
    return (negative(value) ? "-" : "") + std::to_string(magnitude(value));
}

Scalar convert(Scalar input, std::string_view type, Span span) {
    if (!scalar(input.type)) fail("expected a scalar value", span);
    if (type == "bool") return {"bool", input.type == "char" || input.bits != 0};
    if (type == "char") {
        if (input.type == "bool" || negative(input) || !taipan_unicode_scalar_valid(input.bits))
            fail("char requires a Unicode scalar value (0..1114111 excluding surrogates)", span);
        return {"char", input.bits};
    }
    if (type == "int") type = "i64";
    else if (input.type == "bool") fail("numeric conversion requires a numeric value", span);
    const auto [width, sign] = format(type, span);
    std::uint64_t bits{};
    if (taipan_integer_encode(magnitude(input), negative(input), width, sign, &bits))
        fail("integer result is out of range (overflow) for " + std::string(type), span);
    return {std::string(type), bits};
}

Scalar negate(Scalar value, Span span) {
    return calculate(TAIPAN_INT_NEG, value, 0, format(value.type, span), span);
}

Scalar bit_not(Scalar value, Span span) {
    return {value.type, ~value.bits & taipan_integer_mask(format(value.type, span).width)};
}

Scalar binary(BinaryOp op, Scalar left, Scalar right, Span span) {
    const auto a = left.bits, b = right.bits;
    if (op == BinaryOp::ShiftLeft || op == BinaryOp::ShiftRight) {
        const auto [width, sign] = format(left.type, span);
        if (!integer(right.type)) fail("shift requires integer operands", span);
        if (negative(right) || b >= width)
            fail("shift count must be nonnegative and less than the type bit width", span);
        const auto mask = taipan_integer_mask(width);
        if (op == BinaryOp::ShiftLeft) return {left.type, (a << b) & mask};
        const auto high = taipan_integer_negative(a, width, sign) ? mask ^ (mask >> b) : 0;
        return {left.type, (a >> b) | high};
    }
    if (left.type != right.type)
        fail("type mismatch in comptime expression: " + left.type + " and " + right.type, span);
    if (left.type == "bool") {
        if (op == BinaryOp::And) return {"bool", a && b};
        if (op == BinaryOp::Or) return {"bool", a || b};
        if (op != BinaryOp::Equal && op != BinaryOp::NotEqual) fail("invalid binary operand type", span);
    }
    if (is_comparison(op)) {
        // Within either sign group the raw bit patterns preserve numeric order.
        const bool less = negative(left) != negative(right) ? negative(left) : a < b;
        switch (op) {
        case BinaryOp::Less: return {"bool", less};
        case BinaryOp::Greater: return {"bool", !less && a != b};
        case BinaryOp::LessEqual: return {"bool", less || a == b};
        case BinaryOp::GreaterEqual: return {"bool", !less};
        case BinaryOp::Equal: return {"bool", a == b};
        case BinaryOp::NotEqual: return {"bool", a != b};
        default: break;
        }
    }
    const auto type = format(left.type, span);
    switch (op) {
    case BinaryOp::BitAnd: return {left.type, a & b};
    case BinaryOp::BitOr: return {left.type, a | b};
    case BinaryOp::BitXor: return {left.type, a ^ b};
    case BinaryOp::Add: return calculate(TAIPAN_INT_ADD, left, b, type, span);
    case BinaryOp::Subtract: return calculate(TAIPAN_INT_SUB, left, b, type, span);
    case BinaryOp::Multiply: return calculate(TAIPAN_INT_MUL, left, b, type, span);
    case BinaryOp::FloorDivide: return calculate(TAIPAN_INT_FLOOR, left, b, type, span);
    case BinaryOp::Modulo: return calculate(TAIPAN_INT_MOD, left, b, type, span);
    case BinaryOp::Divide: fail("floating-point division is not supported at comptime; use // for integer division", span);
    default: fail("invalid binary operand type", span);
    }
}
} // namespace taipan::ct
