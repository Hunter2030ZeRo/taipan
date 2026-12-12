#pragma once
#include <stdint.h>
#include <float.h>
#if !defined(__STDC_HOSTED__) || __STDC_HOSTED__
#include <string.h>
#endif

/* Shared, allocation-free arithmetic for frontend constants and runtime checks.
   All inputs/results are fixed-width two's-complement bit patterns. */
enum TaipanIntegerOperation { TAIPAN_INT_ADD, TAIPAN_INT_SUB, TAIPAN_INT_MUL, TAIPAN_INT_NEG, TAIPAN_INT_FLOOR, TAIPAN_INT_MOD };
enum TaipanIntegerError { TAIPAN_INT_OK, TAIPAN_INT_OVERFLOW, TAIPAN_INT_ZERO };
static inline uint64_t taipan_integer_mask(unsigned width) {
    return width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
}
static inline int taipan_integer_negative(uint64_t bits, unsigned width, int is_signed) {
    return is_signed && (bits & (UINT64_C(1) << (width - 1))) != 0;
}
static inline uint64_t taipan_integer_magnitude(uint64_t bits, unsigned width, int is_signed) {
    bits &= taipan_integer_mask(width);
    return taipan_integer_negative(bits, width, is_signed) ? (0 - bits) & taipan_integer_mask(width) : bits;
}
static inline int taipan_integer_encode(uint64_t magnitude, int negative, unsigned width, int is_signed, uint64_t* result) {
    const uint64_t limit = is_signed ? (UINT64_C(1) << (width - 1)) - (negative ? 0 : 1) : taipan_integer_mask(width);
    if (magnitude > limit || (!is_signed && negative && magnitude)) return TAIPAN_INT_OVERFLOW;
    *result = (negative ? 0 - magnitude : magnitude) & taipan_integer_mask(width);
    return TAIPAN_INT_OK;
}
static inline int taipan_integer_calculate(unsigned op, uint64_t lhs, uint64_t rhs, unsigned width, int is_signed, uint64_t* result) {
    const uint64_t a = taipan_integer_magnitude(lhs, width, is_signed), b = taipan_integer_magnitude(rhs, width, is_signed);
    int an = taipan_integer_negative(lhs, width, is_signed), bn = taipan_integer_negative(rhs, width, is_signed);
    if (op == TAIPAN_INT_NEG) return taipan_integer_encode(a, !an && a != 0, width, is_signed, result);
    if (op == TAIPAN_INT_ADD || op == TAIPAN_INT_SUB) {
        if (op == TAIPAN_INT_SUB && b) bn = !bn;
        if (an != bn) return a >= b ? taipan_integer_encode(a - b, an, width, is_signed, result)
                                    : taipan_integer_encode(b - a, bn, width, is_signed, result);
        if (a > UINT64_MAX - b) return TAIPAN_INT_OVERFLOW;
        return taipan_integer_encode(a + b, an, width, is_signed, result);
    }
    if (op == TAIPAN_INT_MUL) {
        if (b && a > UINT64_MAX / b) return TAIPAN_INT_OVERFLOW;
        return taipan_integer_encode(a * b, an != bn, width, is_signed, result);
    }
    if (!b) return TAIPAN_INT_ZERO;
    const uint64_t quotient = a / b, remainder = a % b;
    if (op == TAIPAN_INT_MOD)
        return taipan_integer_encode(remainder && an != bn ? b - remainder : remainder, bn, width, is_signed, result);
    return taipan_integer_encode(quotient + (remainder && an != bn), an != bn, width, is_signed, result);
}
static inline int taipan_integer_from_float(double value, unsigned width, int is_signed, uint64_t* result) {
    if (value != value || value > DBL_MAX || value < -DBL_MAX) return TAIPAN_INT_OVERFLOW;
    const int negative = value < 0;
    const double magnitude = negative ? -value : value;
    if (is_signed) {
        const double edge = (double)(UINT64_C(1) << (width - 1));
        if (negative ? (width == 64 ? magnitude > edge : magnitude >= edge + 1.0) : magnitude >= edge)
            return TAIPAN_INT_OVERFLOW;
    } else {
        const double edge = width == 64 ? 18446744073709551616.0 : (double)(UINT64_C(1) << width);
        if (magnitude >= edge || (negative && magnitude >= 1.0)) return TAIPAN_INT_OVERFLOW;
    }
    return taipan_integer_encode((uint64_t)magnitude, negative, width, is_signed, result);
}

static inline unsigned taipan_integer_bit_width(uint64_t value) {
    unsigned width = 0;
    do { ++width; value >>= 1; } while (value);
    return width;
}
static inline int taipan_integer_ratio(uint64_t lhs, uint64_t rhs, unsigned width, int is_signed, double* result) {
    const uint64_t a = taipan_integer_magnitude(lhs, width, is_signed), b = taipan_integer_magnitude(rhs, width, is_signed);
    if (!b) return TAIPAN_INT_ZERO;
    uint64_t bits = (uint64_t)(taipan_integer_negative(lhs, width, is_signed) != taipan_integer_negative(rhs, width, is_signed)) << 63;
    if (a) {
        int exponent = (int)taipan_integer_bit_width(a) - (int)taipan_integer_bit_width(b);
        if (exponent >= 0 ? a < (b << exponent) : (a << -exponent) < b) --exponent;
        const uint64_t numerator = exponent == -64 ? 0 : exponent < 0 ? a << -exponent : a;
        const uint64_t denominator = exponent >= 0 ? b << exponent : b;
        /* The normalized numerator can have 65 bits. Modular subtraction
           still gives the exact remainder, which is smaller than denominator. */
        uint64_t mantissa = 1, rest = numerator - denominator;
        for (unsigned i = 0; i < 52; ++i) {
            mantissa <<= 1;
            if (rest >= denominator - rest) { rest -= denominator - rest; mantissa |= 1; }
            else rest += rest;
        }
        if (rest > denominator - rest || (rest == denominator - rest && (mantissa & 1))) ++mantissa;
        if (mantissa == (UINT64_C(1) << 53)) { mantissa >>= 1; ++exponent; }
        bits |= (uint64_t)(exponent + 1023) << 52;
        bits |= mantissa & ((UINT64_C(1) << 52) - 1);
    }
#if !defined(__STDC_HOSTED__) || __STDC_HOSTED__
    memcpy(result, &bits, sizeof(*result));
#else
    __builtin_memcpy(result, &bits, sizeof(*result));
#endif
    return TAIPAN_INT_OK;
}
