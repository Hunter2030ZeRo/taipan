#include "statistics_internal.h"

/* Keep libm out of programs that only need the mean or variance. Taking the
 * square root before narrowing also avoids overflowing the intermediate f64. */
double __taipan_stats_stdev(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset, uint32_t sample) {
    const Numbers input = {data, stride, kind, width};
    return (double)sqrtl(__taipan_stats_spread(input, n, sample, offset));
}
