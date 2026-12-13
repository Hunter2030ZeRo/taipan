#pragma once

#include "taipan/semantic/symbols.hpp"

namespace taipan {

enum class BitOperation { Count, Transform, Rotate };

struct BitFunction {
    BuiltinId builtin;
    const char* symbol;
    BitOperation operation;

    constexpr const char* name() const { return symbol + std::string_view("std.bits::").size(); }
    constexpr unsigned arity() const { return operation == BitOperation::Rotate ? 2 : 1; }
    constexpr bool counts() const { return operation == BitOperation::Count; }
};

inline constexpr BitFunction bit_functions[]{
    {BuiltinId::BitsCountOnes, "std.bits::count_ones", BitOperation::Count},
    {BuiltinId::BitsLeadingZeros, "std.bits::leading_zeros", BitOperation::Count},
    {BuiltinId::BitsTrailingZeros, "std.bits::trailing_zeros", BitOperation::Count},
    {BuiltinId::BitsReverse, "std.bits::reverse_bits", BitOperation::Transform},
    {BuiltinId::BitsSwapBytes, "std.bits::swap_bytes", BitOperation::Transform},
    {BuiltinId::BitsRotateLeft, "std.bits::rotate_left", BitOperation::Rotate},
    {BuiltinId::BitsRotateRight, "std.bits::rotate_right", BitOperation::Rotate},
};

inline constexpr const BitFunction* bit_function(BuiltinId id) {
    if (id < BuiltinId::BitsCountOnes || id > BuiltinId::BitsRotateRight) return nullptr;
    for (const auto& function : bit_functions)
        if (function.builtin == id) return &function;
    return nullptr;
}

}
