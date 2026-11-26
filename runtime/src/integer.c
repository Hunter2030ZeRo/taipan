#include "taipan/runtime.h"
#include <limits.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "taipan/support/integer.h"

_Static_assert(sizeof(double) == sizeof(uint64_t) && FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024,
    "Taipan f64 requires IEEE binary64");

static _Noreturn void integer_error(const char *message, uint64_t offset) {
    const char prefix[] = "Taipan integer error: ";
    const char location[] = " at source byte ";
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do { digits[--end] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    (void)write(STDERR_FILENO, message, strlen(message));
    (void)write(STDERR_FILENO, location, sizeof(location) - 1);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}

void __taipan_check_shift(int64_t count, uint32_t width, uint64_t offset) {
    if (count < 0 || (uint64_t)count >= width)
        integer_error("shift count must be nonnegative and less than the type bit width", offset);
}

void __taipan_int_check(uint32_t failed, uint64_t offset) {
    if (failed) integer_error("result is out of range (overflow)", offset);
}
uint64_t __taipan_int_binary(uint64_t lhs, uint64_t rhs, uint32_t width, uint32_t is_signed, uint32_t operation, uint64_t offset) {
    uint64_t result;
    const int error = taipan_integer_calculate(operation, lhs, rhs, width, is_signed, &result);
    if (error) integer_error(error == TAIPAN_INT_ZERO ? "division or modulo by zero" : "result is out of range (overflow)", offset);
    return result;
}
uint64_t __taipan_int_convert(uint64_t bits, uint32_t from_width, uint32_t from_signed, uint32_t to_width, uint32_t to_signed, uint64_t offset) {
    uint64_t result;
    if (taipan_integer_encode(taipan_integer_magnitude(bits, from_width, from_signed),
        taipan_integer_negative(bits, from_width, from_signed), to_width, to_signed, &result))
        integer_error("conversion result is out of range", offset);
    return result;
}
uint64_t __taipan_int_from_float(double value, uint32_t width, uint32_t is_signed, uint64_t offset) {
    uint64_t result;
    if (taipan_integer_from_float(value, width, is_signed, &result)) integer_error("conversion result is out of range (nonfinite or overflow)", offset);
    return result;
}

int64_t __taipan_int_floor(int64_t a, int64_t b, uint32_t width, uint32_t remainder, uint64_t offset) {
    if (!b) integer_error("division or modulo by zero", offset);
    if (a == INT64_MIN && b == -1) {
        if (remainder) return 0;
        integer_error("division result is out of range", offset);
    }
    if (!remainder && width == 32 && a == INT32_MIN && b == -1)
        integer_error("division result is out of range", offset);
    const int64_t quotient = a / b, rest = a % b;
    const int adjust = rest && ((a < 0) != (b < 0));
    return remainder ? (adjust ? rest + b : rest) : (adjust ? quotient - 1 : quotient);
}

double __taipan_int_ratio(uint64_t lhs, uint64_t rhs, uint32_t width, uint32_t is_signed, uint64_t offset) {
    double result;
    if (taipan_integer_ratio(lhs, rhs, width, is_signed, &result)) integer_error("division or modulo by zero", offset);
    return result;
}

double __taipan_int_true_divide(int64_t lhs, int64_t rhs, uint64_t offset) {
    return __taipan_int_ratio((uint64_t)lhs, (uint64_t)rhs, 64, 1, offset);
}
