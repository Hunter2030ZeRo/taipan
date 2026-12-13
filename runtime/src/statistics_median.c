#include "statistics_internal.h"

static int compare(const void *a, const void *b) {
    const long double x = *(const long double *)a, y = *(const long double *)b;
    return (x > y) - (x < y);
}

double __taipan_stats_median(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset) {
    if (n < 1) __taipan_builtin_error("statistic requires a non-empty sequence", offset);
    const Numbers input = {data, stride, kind, width};
    if ((uint64_t)n > SIZE_MAX / sizeof(long double))
        __taipan_builtin_error("median input too large", offset);
    long double *items = malloc((size_t)n * sizeof(*items));
    if (!items) __taipan_builtin_error("median allocation failed", offset);
    for (int64_t i = 0; i < n; ++i) {
        items[i] = read_number(input, i);
        if (isnan(items[i])) {
            free(items);
            return NAN;
        }
    }
    qsort(items, (size_t)n, sizeof(*items), compare);
    long double mid = items[n / 2];
    if (n % 2 == 0) mid = (items[n / 2 - 1] + mid) / 2;
    free(items);
    return (double)mid;
}
