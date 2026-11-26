#pragma once
#include <stdint.h>

typedef struct taipan_slice_bounds { int64_t start, length, step; } taipan_slice_bounds;

static inline int64_t taipan_slice_bound(int64_t bound, int64_t length, int negative) {
    const int64_t low = negative ? -1 : 0;
    const int64_t high = negative ? length - 1 : length;
    if (bound < 0) {
        if (bound < -length) return low;
        bound += length;
    }
    if (bound < low) return low;
    return bound > high ? high : bound;
}

static inline int taipan_slice_normalize(taipan_slice_bounds* result, int64_t length,
        int64_t start, int64_t stop, int64_t step, unsigned flags) {
    if (!step) return 0;
    const int negative = step < 0;
    start = flags & 1 ? taipan_slice_bound(start, length, negative) : negative ? length - 1 : 0;
    stop = flags & 2 ? taipan_slice_bound(stop, length, negative) : negative ? -1 : length;
    uint64_t count = 0;
    if (!negative && start < stop) count = (uint64_t)(stop - start - 1) / (uint64_t)step + 1;
    if (negative && start > stop) count = ((uint64_t)start - (uint64_t)stop - 1) / (0 - (uint64_t)step) + 1;
    result->start = count ? start : 0;
    result->length = (int64_t)count;
    result->step = count > 1 ? step : 0;
    return 1;
}
