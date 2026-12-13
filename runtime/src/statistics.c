#include "statistics_internal.h"

/* Neumaier summation keeps small terms through cancellation. Avoid inf-inf
 * in the correction when summing infinities of the same sign. */
typedef struct { long double sum, correction; } Total;

static void add(Total *t, long double x) {
    const long double next = t->sum + x;
    if (isfinite(next))
        t->correction += fabsl(t->sum) >= fabsl(x) ? (t->sum - next) + x : (x - next) + t->sum;
    t->sum = next;
}

static long double average(Numbers input, int64_t n, long double origin) {
    Total total = {0};
    for (int64_t i = 0; i < n; ++i) add(&total, read_number(input, i) - origin);
    return (total.sum + total.correction) / n;
}

double __taipan_stats_mean(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset) {
    if (n < 1) __taipan_builtin_error("statistic requires a non-empty sequence", offset);
    return (double)average((Numbers){data, stride, kind, width}, n, 0);
}

long double __taipan_stats_spread(Numbers input, int64_t n, uint32_t sample, uint64_t offset) {
    if (sample && n < 2) __taipan_builtin_error("sample statistic requires at least two elements", offset);
    if (n < 1) __taipan_builtin_error("statistic requires a non-empty sequence", offset);
    /* Center first to preserve small differences between nearby large integers.
     * Do not form E[x*x] - E[x]*E[x]. */
    const long double origin = read_number(input, 0);
    const long double mean = average(input, n, origin);
    Total squares = {0};
    for (int64_t i = 0; i < n; ++i) {
        const long double delta = (read_number(input, i) - origin) - mean;
        add(&squares, delta * delta);
    }
    return (squares.sum + squares.correction) / (n - sample);
}

double __taipan_stats_variance(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset, uint32_t sample) {
    return (double)__taipan_stats_spread((Numbers){data, stride, kind, width}, n, sample, offset);
}
