#include "taipan/runtime.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "taipan/support/integer.h"
#include <math.h>

static void audit_float(double value, unsigned width, int sign) {
    const long double modulus = (long double)((unsigned __int128)1 << width);
    const long double low = sign ? -modulus / 2 : 0, high = sign ? modulus / 2 - 1 : modulus - 1;
    const long double truncated = truncl((long double)value);
    const int valid = isfinite(value) && truncated >= low && truncated <= high;
    uint64_t actual = 0;
    const int error = taipan_integer_from_float(value, width, sign, &actual);
    if ((!error) != valid) abort();
    if (valid) {
        const uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
        const uint64_t expected = (uint64_t)(__int128)truncated & mask;
        if (actual != expected || __taipan_int_from_float(value, width, sign, 0) != expected) abort();
    }
}

static void audit_width(uint64_t left, uint64_t right, unsigned width, int sign) {
    double floating;
    memcpy(&floating, &left, sizeof(floating));
    audit_float(floating, width, sign);
    const uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
    left &= mask; right &= mask;
    const __int128 modulus = (__int128)1 << width;
    __int128 a = left, b = right;
    if (sign && a >= modulus / 2) a -= modulus;
    if (sign && b >= modulus / 2) b -= modulus;
    const __int128 low = sign ? -modulus / 2 : 0, high = sign ? modulus / 2 - 1 : modulus - 1;
    for (unsigned op = TAIPAN_INT_ADD; op <= TAIPAN_INT_MOD; ++op) {
        uint64_t actual = 0;
        const int error = taipan_integer_calculate(op, left, right, width, sign, &actual);
        __int128 expected = 0;
        int overflow = 0;
        if (op == TAIPAN_INT_ADD) expected = a + b;
        else if (op == TAIPAN_INT_SUB) expected = a - b;
        else if (op == TAIPAN_INT_MUL) {
            if (!sign) {
                const unsigned __int128 product = (unsigned __int128)left * right;
                overflow = product > (unsigned __int128)high;
                expected = (__int128)(product & mask);
            } else expected = a * b;
        } else if (op == TAIPAN_INT_NEG) expected = -a;
        else if (!b) { if (error != TAIPAN_INT_ZERO) abort(); continue; }
        else if (op == TAIPAN_INT_FLOOR) {
            expected = a / b;
            if (a % b && ((a < 0) != (b < 0))) --expected;
        } else {
            expected = a % b;
            if (expected && ((a < 0) != (b < 0))) expected += b;
        }
        overflow |= expected < low || expected > high;
        if (error != (overflow ? TAIPAN_INT_OVERFLOW : TAIPAN_INT_OK)) abort();
        if (!error && (actual != ((uint64_t)expected & mask)
            || __taipan_int_binary(left, right, width, sign, op, 0) != actual)) abort();
    }
    if (right) (void)__taipan_int_ratio(left, right, width, sign, 0);
}

static uint64_t bits(double value) { uint64_t result; memcpy(&result, &value, sizeof(result)); return result; }
static void require(int condition) { if (!condition) abort(); }

int main(void) {
    const double floating_edges[] = {-INFINITY, INFINITY, NAN, -0.0, -0.9, -1.0, -128.9, -129.0,
        127.9, 128.0, 255.9, 256.0, -9223372036854775808.0, 9223372036854775808.0, 18446744073709551616.0};
    for (unsigned width = 8; width <= 64; width *= 2)
        for (int sign = 0; sign <= 1; ++sign)
            for (unsigned i = 0; i < sizeof(floating_edges) / sizeof(floating_edges[0]); ++i) audit_float(floating_edges[i], width, sign);
    require(bits(__taipan_int_true_divide(9007199254740993, 3, 0)) == bits(3002399751580331.0));
    require(bits(__taipan_int_true_divide(0, -1, 0)) == UINT64_C(0x8000000000000000));
    require(bits(__taipan_int_true_divide(INT64_MIN, -1, 0)) == bits(9223372036854775808.0));
    require(__taipan_int_floor(INT64_MIN, -1, 64, 1, 0) == 0);
    uint64_t state = 2030;
    for (unsigned i = 0; i < 100000; ++i) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        int64_t a; memcpy(&a, &state, sizeof(a));
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        int64_t b; memcpy(&b, &state, sizeof(b));
        if (!b) b = 1;
        audit_width((uint64_t)a, (uint64_t)b, 8U << (i % 4), (i / 4) % 2);
        (void)__taipan_int_true_divide(a, b, 0);
        const int64_t rest = __taipan_int_floor(a, b, 64, 1, 0);
        require(!rest || ((rest < 0) == (b < 0)));
        const uint64_t magnitude = rest < 0 ? 0 - (uint64_t)rest : (uint64_t)rest;
        const uint64_t divisor = b < 0 ? 0 - (uint64_t)b : (uint64_t)b;
        require(magnitude < divisor);
        if (a != INT64_MIN || b != -1) (void)__taipan_int_floor(a, b, 64, 0, 0);
        __taipan_check_shift(i % 64, 64, 0);
    }
    puts("integer sanitizer audit passed");
    return 0;
}
