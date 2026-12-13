#pragma once

#include "taipan/runtime.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const unsigned char *data;
    int64_t stride;
    uint32_t kind, width;
} Numbers;

/* Stride is in elements and may be negative. A single-element slice can
 * carry an arbitrary stride, so apply the index before the element size. */
static inline long double read_number(Numbers input, int64_t index) {
    const unsigned char *p = input.data + (index * input.stride) * (int64_t)(input.width / 8);
#define LOAD(type) do { type value; memcpy(&value, p, sizeof(value)); return value; } while (0)
    if (input.kind == TAIPAN_FLOAT) {
        if (input.width == 32) LOAD(float);
        LOAD(double);
    }
    if (input.kind == TAIPAN_SIGNED) {
        switch (input.width) {
        case 8: LOAD(int8_t);
        case 16: LOAD(int16_t);
        case 32: LOAD(int32_t);
        case 64: LOAD(int64_t);
        }
    } else {
        switch (input.width) {
        case 8: LOAD(uint8_t);
        case 16: LOAD(uint16_t);
        case 32: LOAD(uint32_t);
        case 64: LOAD(uint64_t);
        }
    }
    abort();
#undef LOAD
}

long double __taipan_stats_spread(Numbers input, int64_t n, uint32_t sample, uint64_t offset);
