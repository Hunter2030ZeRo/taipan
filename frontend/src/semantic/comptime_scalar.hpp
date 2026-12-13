#pragma once

#include "taipan/syntax/ast.hpp"
#include <string_view>

namespace taipan::ct {

// Integers use the same width-limited two's-complement bits as the runtime.
struct Scalar {
    std::string type;
    std::uint64_t bits{};
};

bool integer(std::string_view type);
bool scalar(std::string_view type);
bool negative(const Scalar& value);
Scalar literal(std::string_view text, std::string_view type, Span span);
std::string spelling(const Scalar& value);
Scalar convert(Scalar input, std::string_view type, Span span);
Scalar binary(BinaryOp op, Scalar left, Scalar right, Span span);
Scalar negate(Scalar value, Span span);
Scalar bit_not(Scalar value, Span span);

} // namespace taipan::ct
