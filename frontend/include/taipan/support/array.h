#pragma once
#include "taipan/support/integer.h"

static inline int taipan_array_index(uint64_t bits, unsigned width, int is_signed, uint64_t length, uint64_t* result) {
    const uint64_t magnitude = taipan_integer_magnitude(bits, width, is_signed);
    if (taipan_integer_negative(bits, width, is_signed)) {
        if (magnitude > length) return 0;
        *result = length - magnitude;
    } else *result = magnitude;
    return *result < length;
}
