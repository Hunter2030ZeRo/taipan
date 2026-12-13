#include "comptime_scalar.hpp"
#include "taipan/semantic/types.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/integer.h"
#include "taipan/support/numeric_parse.h"
#include "taipan/support/utf8.h"
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>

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

Scalar real(float value) { return {"f32", std::bit_cast<std::uint32_t>(value)}; }
Scalar real(double value) { return {"f64", std::bit_cast<std::uint64_t>(value)}; }

// from_chars reports both overflow and rounded-to-zero underflow as range
// errors. Compare decimal orders without capping the exponent to a fixed size
// or adding potentially overflowing signed magnitudes.
double floating_range_result(std::string_view digits) {
    const bool negative = digits.starts_with('-');
    if (negative || digits.starts_with('+')) digits.remove_prefix(1);
    const auto exponent_at = digits.find_first_of("eE");
    const auto significand = digits.substr(0, exponent_at);
    const auto dot = significand.find('.');
    auto order = static_cast<std::int64_t>(dot == std::string_view::npos ? significand.size() : dot);
    for (const auto ch : significand) {
        if (ch == '0' || ch == '.') { if (ch != '.') --order; }
        else break;
    }
    bool large = order > 0;
    if (exponent_at != std::string_view::npos) {
        auto exponent = digits.substr(exponent_at + 1);
        const bool minus = exponent.starts_with('-');
        if (minus || exponent.starts_with('+')) exponent.remove_prefix(1);
        std::uint64_t magnitude = 0;
        for (const auto ch : exponent) {
            const auto digit = static_cast<unsigned>(ch - '0');
            magnitude = magnitude > (UINT64_MAX - digit) / 10 ? UINT64_MAX : magnitude * 10 + digit;
        }
        if (minus) large = order > 0 && magnitude < static_cast<std::uint64_t>(order);
        else large = order >= 0 ? order > 0 || magnitude > 0
            : magnitude > static_cast<std::uint64_t>(-(order + 1)) + 1;
    }
    const auto value = large ? std::numeric_limits<double>::infinity() : 0.0;
    return negative ? -value : value;
}

template<typename T>
Scalar parse_real(std::string_view text, Span span) {
    T value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ptr != text.data() + text.size()) fail("invalid numeric string", span);
    if (parsed.ec == std::errc::result_out_of_range) return real(static_cast<T>(floating_range_result(text)));
    if (parsed.ec != std::errc{}) fail("invalid numeric string", span);
    return real(value);
}

template<typename T>
Scalar float_binary(BinaryOp op, T a, T b, Span span) {
    switch (op) {
    case BinaryOp::Add: return real(a + b);
    case BinaryOp::Subtract: return real(a - b);
    case BinaryOp::Multiply: return real(a * b);
    case BinaryOp::Divide: return real(a / b);
    case BinaryOp::Less: return {"bool", a < b};
    case BinaryOp::Greater: return {"bool", a > b};
    case BinaryOp::LessEqual: return {"bool", a <= b};
    case BinaryOp::GreaterEqual: return {"bool", a >= b};
    case BinaryOp::Equal: return {"bool", a == b};
    case BinaryOp::NotEqual: return {"bool", a != b};
    default: fail("invalid floating-point operand type", span);
    }
}
} // namespace

bool integer(std::string_view type) { return types().named_integer(type).has_value(); }
bool floating(std::string_view type) { return type == "f32" || type == "f64"; }
bool scalar(std::string_view type) { return type == "bool" || type == "char" || floating(type) || integer(type); }

double float_value(const Scalar& value) {
    if (value.type == "f32") return std::bit_cast<float>(static_cast<std::uint32_t>(value.bits));
    return std::bit_cast<double>(value.bits);
}

Scalar parse_float(std::string_view text, Span span) {
    std::size_t size = 0;
    if (taipan_parse_float_text(text.data(), text.size(), nullptr, &size)) fail("invalid numeric string", span);
    std::string normalized(size + 1, '\0');
    (void)taipan_parse_float_text(text.data(), text.size(), normalized.data(), &size);
    normalized.resize(size);
    std::string_view input = normalized;
    if (input.starts_with('+')) input.remove_prefix(1);
    return parse_real<double>(input, span);
}

Scalar parse_int(std::string_view text, std::int64_t base, Span span) {
    std::int64_t value{};
    const auto error = taipan_parse_integer_text(text.data(), text.size(), base, &value);
    if (error) fail(taipan_parse_error_message(error), span);
    return {"i64", static_cast<std::uint64_t>(value)};
}

bool negative(const Scalar& value) {
    if (floating(value.type)) return std::signbit(float_value(value));
    if (value.type == "char" || value.type == "bool") return false;
    const auto [width, sign] = format(value.type, {});
    return taipan_integer_negative(value.bits, width, sign);
}

Scalar literal(std::string_view text, std::string_view type, Span span) {
    if (type == "f32") return parse_real<float>(text, span);
    if (type == "f64") return parse_real<double>(text, span);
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
    if (floating(value.type)) {
        // Match runtime str() and round-trip the folded literal through LLVM.
        char text[64];
        const int precision = value.type == "f32" ? std::numeric_limits<float>::max_digits10
                                                  : std::numeric_limits<double>::max_digits10;
        const auto result = std::to_chars(text, text + sizeof(text), float_value(value), std::chars_format::general, precision);
        return {text, result.ptr};
    }
    return (negative(value) ? "-" : "") + std::to_string(magnitude(value));
}

Scalar convert(Scalar input, std::string_view type, Span span) {
    if (!scalar(input.type)) fail("expected a scalar value", span);
    if (type == "bool") {
        if (floating(input.type)) return {"bool", float_value(input) != 0};
        return {"bool", input.type == "char" || input.bits != 0};
    }
    if (type == "float" || floating(type)) {
        if (input.type == "char" || (input.type == "bool" && type != "float"))
            fail("numeric conversion requires a numeric value", span);
        if (floating(input.type)) {
            const double value = float_value(input);
            return type == "f32" ? real(static_cast<float>(value)) : real(value);
        }
        // Go directly from the integer to the target precision to avoid double rounding.
        const auto value = magnitude(input);
        const bool minus = negative(input);
        if (type == "f32") return real(minus ? -static_cast<float>(value) : static_cast<float>(value));
        return real(minus ? -static_cast<double>(value) : static_cast<double>(value));
    }
    if (type == "char") {
        if (input.type == "bool" || floating(input.type) || negative(input) || !taipan_unicode_scalar_valid(input.bits))
            fail("char requires a Unicode scalar value (0..1114111 excluding surrogates)", span);
        return {"char", input.bits};
    }
    if (type == "int") type = "i64";
    else if (input.type == "bool") fail("numeric conversion requires a numeric value", span);
    const auto [width, sign] = format(type, span);
    std::uint64_t bits{};
    const auto error = floating(input.type) ? taipan_integer_from_float(float_value(input), width, sign, &bits)
                                            : taipan_integer_encode(magnitude(input), negative(input), width, sign, &bits);
    if (error)
        fail("integer result is out of range (overflow) for " + std::string(type), span);
    return {std::string(type), bits};
}

Scalar negate(Scalar value, Span span) {
    if (floating(value.type)) {
        value.bits ^= UINT64_C(1) << (value.type == "f32" ? 31 : 63);
        return value;
    }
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
    if (floating(left.type)) {
        const auto lhs = float_value(left), rhs = float_value(right);
        if (left.type == "f32") return float_binary(op, static_cast<float>(lhs), static_cast<float>(rhs), span);
        return float_binary(op, lhs, rhs, span);
    }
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
    case BinaryOp::Divide: {
        double value{};
        if (taipan_integer_ratio(a, b, type.width, type.sign, &value)) fail("integer division or modulo by zero", span);
        return real(value);
    }
    default: fail("invalid binary operand type", span);
    }
}
} // namespace taipan::ct
