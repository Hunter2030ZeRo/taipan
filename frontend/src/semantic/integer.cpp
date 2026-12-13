#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/integer.h"
#include "taipan/support/numeric_parse.h"
#include "taipan/support/utf8.h"
#include "taipan/semantic/bits.hpp"
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>

namespace taipan {
namespace {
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
}
std::optional<std::string_view> Semantic::constant_string(AstExprId id) const {
    if (const auto* literal = std::get_if<AstStringExpr>(&ast_.expr(id).kind)) return literal->value;
    if (const auto symbol = model_.expressions.at(id).symbol)
        if (const auto found = constant_initializers_.find(*symbol); found != constant_initializers_.end()) return constant_string(found->second);
    return {};
}

const AstArrayExpr* Semantic::constant_array(AstExprId id) const {
    if (const auto* array = std::get_if<AstArrayExpr>(&ast_.expr(id).kind)) return array;
    if (const auto symbol = model_.expressions.at(id).symbol)
        if (const auto found = constant_initializers_.find(*symbol); found != constant_initializers_.end()) return constant_array(found->second);
    return nullptr;
}

std::optional<bool> Semantic::constant_boolean(AstExprId id) const {
    const auto& info = model_.expressions.at(id);
    if (info.type != model_.types.boolean()) return {};
    if (const auto* literal = std::get_if<AstBoolExpr>(&ast_.expr(id).kind)) return literal->value;
    if (info.symbol)
        if (const auto found = constant_initializers_.find(*info.symbol); found != constant_initializers_.end()) return constant_boolean(found->second);
    if (const auto* unary = std::get_if<AstNotExpr>(&ast_.expr(id).kind))
        if (const auto value = constant_boolean(unary->operand)) return !*value;
    const auto* call = std::get_if<AstCallExpr>(&ast_.expr(id).kind);
    if (!call) return {};
    auto truth = [&](AstExprId argument) -> std::optional<bool> {
        const auto type = model_.expressions.at(argument).type;
        if (type == model_.types.boolean()) return constant_boolean(argument);
        if (type == model_.types.character()) return true;
        if (type == model_.types.none()) return false;
        if (const auto value = constant_integer(argument)) return value->bits != 0;
        if (const auto value = constant_float(argument)) return *value != 0;
        if (const auto value = constant_string(argument)) return !value->empty();
        if (const auto length = sequence_length(argument)) return *length != 0;
        return {};
    };
    const auto builtin = model_.expressions.at(call->callee).builtin;
    if (builtin == BuiltinId::BoolConvert) return call->arguments.empty() ? std::optional<bool>(false) : truth(call->arguments.front());
    if (builtin == BuiltinId::All || builtin == BuiltinId::Any) {
        const auto* array = constant_array(call->arguments.front());
        if (!array) return {};
        const bool all = builtin == BuiltinId::All;
        for (const auto element : array->elements) {
            const auto value = truth(element);
            if (!value) return {};
            if (*value != all) return !all;
        }
        return all;
    }
    return {};
}

std::optional<std::uint32_t> Semantic::constant_character(AstExprId id) const {
    const auto& info = model_.expressions.at(id);
    if (info.type != model_.types.character()) return {};
    const auto& expression = ast_.expr(id);
    if (const auto* literal = std::get_if<AstCharExpr>(&expression.kind)) return literal->value;
    if (info.symbol)
        if (const auto found = constant_initializers_.find(*info.symbol); found != constant_initializers_.end())
            return constant_character(found->second);
    const auto* call = std::get_if<AstCallExpr>(&expression.kind);
    if (!call || model_.expressions.at(call->callee).builtin != BuiltinId::CharConvert) return {};
    const auto argument = call->arguments.front();
    if (const auto value = constant_integer(argument)) {
        const auto negative = taipan_integer_negative(value->bits, model_.types.integer_width(value->type), model_.types.integer_signed(value->type));
        if (negative || !taipan_unicode_scalar_valid(value->bits))
            throw DiagnosticError(DiagnosticKind::Semantic, "char requires a Unicode scalar value (0..1114111 excluding surrogates)", expression.span);
        return static_cast<std::uint32_t>(value->bits);
    }
    if (const auto value = constant_string(argument)) {
        std::size_t offset = 0;
        std::uint32_t point = 0;
        if (!taipan_utf8_next(value->data(), value->size(), &offset, &point) || offset != value->size())
            throw DiagnosticError(DiagnosticKind::Semantic, "char conversion requires exactly one Unicode scalar value", expression.span);
        return point;
    }
    return constant_character(argument);
}

std::uint64_t Semantic::parse_integer(const AstIntegerExpr& literal, TypeId type, Span span) const {
    std::string_view text = literal.text;
    const bool negative = text.starts_with('-');
    if (negative) text.remove_prefix(1);
    std::uint64_t magnitude{}, bits{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), magnitude);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()
        || taipan_integer_encode(magnitude, negative, model_.types.integer_width(type), model_.types.integer_signed(type), &bits))
        throw DiagnosticError(DiagnosticKind::Semantic, "integer literal out of range for " + std::string(model_.types.name(type))
            + (type == model_.types.i64() ? " (signed 64-bit range)" : ""), span);
    return bits;
}

std::optional<Semantic::IntegerConstant> Semantic::constant_integer(AstExprId id) const {
    const auto& info = model_.expressions.at(id);
    if (!model_.types.is_integer(info.type)) return {};
    const auto width = model_.types.integer_width(info.type);
    const bool sign = model_.types.integer_signed(info.type);
    const auto mask = taipan_integer_mask(width);
    const auto& kind = ast_.expr(id).kind;
    auto result = [&](std::uint64_t bits) { return IntegerConstant{bits & mask, info.type}; };
    auto checked = [&](int error, std::uint64_t bits) -> IntegerConstant {
        if (error) throw DiagnosticError(DiagnosticKind::Semantic,
            error == TAIPAN_INT_ZERO ? "integer division or modulo by zero" : "integer result is out of range (overflow)", ast_.expr(id).span);
        return result(bits);
    };
    if (std::holds_alternative<AstIntegerExpr>(kind)) return result(model_.integer_literals.at(id));
    if (info.symbol) {
        if (const auto found = constant_initializers_.find(*info.symbol); found != constant_initializers_.end()) return constant_integer(found->second);
    }
    if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
        const auto callee = model_.expressions.find(call->callee);
        if (callee == model_.expressions.end()) return {};
        if (callee->second.builtin == BuiltinId::Length)
            if (const auto length = sequence_length(call->arguments.front())) return result(*length);
        const auto builtin = callee->second.builtin;
        if (builtin && bit_function(*builtin)) {
            const auto input = constant_integer(call->arguments.front());
            if (!input) return {};
            const auto bits = input->bits;
            const auto w = model_.types.integer_width(input->type);
            switch (*builtin) {
            case BuiltinId::BitsCountOnes: return result(std::popcount(bits));
            case BuiltinId::BitsLeadingZeros: return result(std::countl_zero(bits) - (64 - w));
            case BuiltinId::BitsTrailingZeros: return result(bits ? std::countr_zero(bits) : w);
            case BuiltinId::BitsSwapBytes: return result(std::byteswap(bits) >> (64 - w));
            case BuiltinId::BitsReverse: {
                std::uint64_t reversed = 0;
                for (unsigned i = 0; i < w; ++i) reversed = (reversed << 1) | ((bits >> i) & 1);
                return result(reversed);
            }
            case BuiltinId::BitsRotateLeft: case BuiltinId::BitsRotateRight: {
                const auto distance = constant_integer(call->arguments[1]);
                if (!distance) return {};
                const auto left = (*builtin == BuiltinId::BitsRotateLeft ? distance->bits : 0 - distance->bits) % w;
                return result(left ? (bits << left) | (bits >> (w - left)) : bits);
            }
            default: return {};
            }
        }
        if (builtin == BuiltinId::Abs) {
            const auto input = constant_integer(call->arguments.front());
            if (!input) return {};
            if (!taipan_integer_negative(input->bits, width, sign)) return result(input->bits);
            std::uint64_t bits{};
            const auto error = taipan_integer_calculate(TAIPAN_INT_NEG, input->bits, 0, width, sign, &bits);
            return checked(error, bits);
        }
        if (builtin == BuiltinId::Min || builtin == BuiltinId::Max || builtin == BuiltinId::Sum) {
            const std::vector<AstExprId>* arguments = &call->arguments;
            const auto* array = constant_array(call->arguments.front());
            if (array) arguments = &array->elements;
            else if (builtin == BuiltinId::Sum || call->arguments.size() == 1) return {};
            std::uint64_t value = 0;
            bool initial = builtin == BuiltinId::Sum;
            if (builtin == BuiltinId::Sum && call->arguments.size() == 2) {
                const auto start = constant_integer(call->arguments[1]);
                if (!start) return {};
                value = start->bits;
            }
            for (const auto argument : *arguments) {
                const auto input = constant_integer(argument);
                if (!input) return {};
                if (!initial) { value = input->bits; initial = true; continue; }
                if (builtin == BuiltinId::Sum) {
                    std::uint64_t next{};
                    const auto error = taipan_integer_calculate(TAIPAN_INT_ADD, value, input->bits, width, sign, &next);
                    value = checked(error, next).bits;
                } else {
                    const auto sign_bit = sign ? UINT64_C(1) << (width - 1) : 0;
                    const auto lhs = value ^ sign_bit, rhs = input->bits ^ sign_bit;
                    if (builtin == BuiltinId::Min ? rhs < lhs : rhs > lhs) value = input->bits;
                }
            }
            return initial ? std::optional<IntegerConstant>(result(value)) : std::nullopt;
        }
        if (builtin == BuiltinId::Ord) {
            const auto argument = call->arguments.front();
            if (const auto value = constant_character(argument)) return result(*value);
            if (const auto value = constant_string(argument)) {
                std::size_t offset = 0;
                std::uint32_t point = 0;
                if (!taipan_utf8_next(value->data(), value->size(), &offset, &point) || offset != value->size())
                    throw DiagnosticError(DiagnosticKind::Semantic, "ord requires exactly one Unicode scalar value", ast_.expr(id).span);
                return result(point);
            }
            if (const auto* string_call = std::get_if<AstCallExpr>(&ast_.expr(argument).kind)) {
                const auto operation = model_.expressions.at(string_call->callee).builtin;
                if (operation == BuiltinId::Chr) {
                    if (const auto value = constant_integer(string_call->arguments.front())) return result(value->bits);
                } else if (operation == BuiltinId::StringFromChar) {
                    if (const auto value = constant_character(string_call->arguments.front())) return result(*value);
                }
            }
            return {};
        }
        if (builtin != BuiltinId::IntegerConvert && builtin != BuiltinId::IntConvert) return {};
        if (call->arguments.empty()) return result(0);
        if (builtin == BuiltinId::IntConvert) if (const auto text = constant_string(call->arguments.front())) {
            std::int64_t base = 10;
            if (call->arguments.size() == 2) {
                const auto argument = constant_integer(call->arguments[1]);
                if (!argument) return {};
                base = static_cast<std::int64_t>(argument->bits);
            }
            std::int64_t value = 0;
            const auto error = taipan_parse_integer_text(text->data(), text->size(), base, &value);
            if (error) throw DiagnosticError(DiagnosticKind::Semantic, taipan_parse_error_message(error), ast_.expr(id).span);
            return result(static_cast<std::uint64_t>(value));
        }
        if (builtin == BuiltinId::IntConvert)
            if (const auto value = constant_boolean(call->arguments.front())) return result(*value);

        std::uint64_t bits{};
        if (const auto input = constant_character(call->arguments.front())) {
            const auto error = taipan_integer_encode(*input, false, width, sign, &bits);
            return checked(error, bits);
        }
        if (const auto input = constant_integer(call->arguments.front())) {
            const auto source_width = model_.types.integer_width(input->type);
            const bool source_sign = model_.types.integer_signed(input->type);
            const auto error = taipan_integer_encode(taipan_integer_magnitude(input->bits, source_width, source_sign),
                taipan_integer_negative(input->bits, source_width, source_sign), width, sign, &bits);
            return checked(error, bits);
        }
        if (const auto input = constant_float(call->arguments.front())) {
            const auto error = taipan_integer_from_float(*input, width, sign, &bits);
            return checked(error, bits);
        }
        return {};
    }
    if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) {
        if (const auto operand = constant_integer(unary->operand)) {
            std::uint64_t bits{};
            const auto error = taipan_integer_calculate(TAIPAN_INT_NEG, operand->bits, 0, width, sign, &bits);
            return checked(error, bits);
        }
    }
    if (const auto* unary = std::get_if<AstBitNotExpr>(&kind)) {
        if (const auto operand = constant_integer(unary->operand)) return result(~operand->bits);
    }
    if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) {
        const auto lhs = constant_integer(binary->lhs), rhs = constant_integer(binary->rhs);
        if (!lhs || !rhs) return {};
        const auto a = lhs->bits, b = rhs->bits;
        switch (binary->op) {
        case BinaryOp::BitAnd: return result(a & b);
        case BinaryOp::BitOr: return result(a | b);
        case BinaryOp::BitXor: return result(a ^ b);
        case BinaryOp::ShiftLeft:
        case BinaryOp::ShiftRight: {
            if (taipan_integer_negative(b, model_.types.integer_width(rhs->type), model_.types.integer_signed(rhs->type)) || b >= width) return {};
            if (binary->op == BinaryOp::ShiftLeft) return result(a << b);
            const auto shifted = a >> b;
            return result(sign && b && taipan_integer_negative(a, width, sign) ? shifted | (mask ^ (mask >> b)) : shifted);
        }
        default: break;
        }
        unsigned op;
        switch (binary->op) {
        case BinaryOp::Add: op = TAIPAN_INT_ADD; break;
        case BinaryOp::Subtract: op = TAIPAN_INT_SUB; break;
        case BinaryOp::Multiply: op = TAIPAN_INT_MUL; break;
        case BinaryOp::FloorDivide: op = TAIPAN_INT_FLOOR; break;
        case BinaryOp::Modulo: op = TAIPAN_INT_MOD; break;
        default: return {};
        }
        std::uint64_t bits{};
        const auto error = taipan_integer_calculate(op, a, b, width, sign, &bits);
        return checked(error, bits);
    }
    return {};
}

void Semantic::validate_integer_constant(AstExprId id) const { (void)constant_integer(id); }

std::optional<double> Semantic::constant_float(AstExprId id) const {
    const auto& info = model_.expressions.at(id);
    if (!model_.types.is_float(info.type)) return {};
    const auto& kind = ast_.expr(id).kind;
    auto round = [&](double value) -> double { return info.type == model_.types.f32() ? static_cast<float>(value) : value; };
    if (info.symbol) {
        if (const auto found = constant_initializers_.find(*info.symbol); found != constant_initializers_.end()) return constant_float(found->second);
    }
    const std::string* text = nullptr;
    if (const auto* literal = std::get_if<AstFloatExpr>(&kind)) text = &literal->text;
    if (const auto* literal = std::get_if<AstIntegerExpr>(&kind)) text = &literal->text;
    if (text) {
        double value{};
        std::errc error;
        if (info.type == model_.types.f32()) {
            float narrowed{};
            error = std::from_chars(text->data(), text->data() + text->size(), narrowed).ec;
            value = narrowed;
        } else error = std::from_chars(text->data(), text->data() + text->size(), value).ec;
        if (error == std::errc::result_out_of_range) {
            value = floating_range_result(*text);
        } else if (error != std::errc{}) return {};
        return value;
    }
    if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) {
        if (const auto input = constant_float(unary->operand)) return round(-*input);
    }
    if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
        const auto callee = model_.expressions.find(call->callee);
        if (callee == model_.expressions.end()) return {};
        const auto builtin = callee->second.builtin;
        if (builtin == BuiltinId::Abs) {
            if (const auto value = constant_float(call->arguments.front())) return std::fabs(*value);
            return {};
        }
        if (builtin == BuiltinId::Min || builtin == BuiltinId::Max || builtin == BuiltinId::Sum) {
            const std::vector<AstExprId>* arguments = &call->arguments;
            const auto* array = constant_array(call->arguments.front());
            if (array) arguments = &array->elements;
            else if (builtin == BuiltinId::Sum || call->arguments.size() == 1) return {};
            double value = 0;
            bool initial = builtin == BuiltinId::Sum;
            if (builtin == BuiltinId::Sum && call->arguments.size() == 2) {
                const auto start = constant_float(call->arguments[1]);
                if (!start) return {};
                value = *start;
            }
            for (const auto argument : *arguments) {
                const auto input = constant_float(argument);
                if (!input) return {};
                if (!initial) { value = *input; initial = true; continue; }
                if (builtin == BuiltinId::Sum) value = round(value + *input);
                else if (builtin == BuiltinId::Min ? *input < value : *input > value) value = *input;
            }
            return initial ? std::optional<double>(value) : std::nullopt;
        }
        if (builtin != BuiltinId::Float32 && builtin != BuiltinId::Float64 && builtin != BuiltinId::FloatConvert) return {};
        if (call->arguments.empty()) return 0;
        if (builtin == BuiltinId::FloatConvert) if (const auto text = constant_string(call->arguments.front())) {
            std::size_t size = 0;
            if (taipan_parse_float_text(text->data(), text->size(), nullptr, &size))
                throw DiagnosticError(DiagnosticKind::Semantic, "invalid numeric string", ast_.expr(id).span);
            std::string normalized(size + 1, '\0');
            (void)taipan_parse_float_text(text->data(), text->size(), normalized.data(), &size);
            normalized.resize(size);
            std::string_view input = normalized;
            if (input.starts_with('+')) input.remove_prefix(1);
            double value = 0;
            const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
            if (parsed.ec == std::errc::result_out_of_range) {
                return floating_range_result(input);
            }
            if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size())
                throw DiagnosticError(DiagnosticKind::Semantic, "invalid numeric string", ast_.expr(id).span);
            return value;
        }
        if (builtin == BuiltinId::FloatConvert)
            if (const auto value = constant_boolean(call->arguments.front())) return *value ? 1.0 : 0.0;
        if (const auto input = constant_float(call->arguments.front())) return round(*input);
        if (const auto input = constant_integer(call->arguments.front())) {
            const auto width = model_.types.integer_width(input->type);
            const auto sign = model_.types.integer_signed(input->type);
            const auto magnitude = taipan_integer_magnitude(input->bits, width, sign);
            // Convert directly to the target precision, avoiding double rounding.
            double value = info.type == model_.types.f32() ? static_cast<float>(magnitude) : static_cast<double>(magnitude);
            return taipan_integer_negative(input->bits, width, sign) ? -value : value;
        }
    }
    if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) {
        if (binary->op == BinaryOp::Divide && model_.types.is_integer(model_.expressions.at(binary->lhs).type)) {
            const auto a = constant_integer(binary->lhs), b = constant_integer(binary->rhs);
            if (!a || !b) return {};
            double value;
            if (taipan_integer_ratio(a->bits, b->bits, model_.types.integer_width(a->type), model_.types.integer_signed(a->type), &value))
                throw DiagnosticError(DiagnosticKind::Semantic, "integer division or modulo by zero", ast_.expr(id).span);
            return value;
        }
        const auto a = constant_float(binary->lhs), b = constant_float(binary->rhs);
        if (!a || !b) return {};
        switch (binary->op) {
        case BinaryOp::Add: return round(*a + *b);
        case BinaryOp::Subtract: return round(*a - *b);
        case BinaryOp::Multiply: return round(*a * *b);
        case BinaryOp::Divide: return round(*a / *b);
        default: break;
        }
    }
    return {};
}
}
