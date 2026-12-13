#pragma once

#include "taipan/syntax/ast.hpp"
#include <string_view>

namespace taipan::ct {

// Integers use the same width-limited two's-complement bits as the runtime.
// Floats store their IEEE representation in the low 32 or 64 bits.
struct Scalar {
    std::string type;
    std::uint64_t bits{};
};

bool integer(std::string_view type);
bool floating(std::string_view type);
double float_value(const Scalar& value);
Scalar parse_float(std::string_view text, Span span);
Scalar parse_int(std::string_view text, std::int64_t base, Span span);
bool scalar(std::string_view type);
bool negative(const Scalar& value);
Scalar literal(std::string_view text, std::string_view type, Span span);
std::string spelling(const Scalar& value);
Scalar convert(Scalar input, std::string_view type, Span span);
Scalar binary(BinaryOp op, Scalar left, Scalar right, Span span);
Scalar negate(Scalar value, Span span);
Scalar bit_not(Scalar value, Span span);

} // namespace taipan::ct
