#define _POSIX_C_SOURCE 200809L
#include "taipan/random_time.h"
#include "taipan/runtime.h"

#include <time.h>

static struct timespec query(clockid_t clock, uint64_t offset) {
    struct timespec now;
    if (clock_gettime(clock, &now)) __taipan_builtin_error("clock query failed", offset);
    return now;
}

static double seconds(clockid_t clock, uint64_t offset) {
    const struct timespec now = query(clock, offset);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

static int64_t nanoseconds(clockid_t clock, uint64_t offset) {
    const struct timespec now = query(clock, offset);
    const int64_t billion = 1000000000;
    /* A pre-epoch timestamp stores floor(seconds) and a positive remainder.
     * Move the fraction to the negative side before the checked multiply. */
    const int64_t sec = now.tv_sec < 0 ? now.tv_sec + 1 : now.tv_sec;
    const int64_t ns = now.tv_sec < 0 ? now.tv_nsec - billion : now.tv_nsec;
    if (ns < 0 ? sec < (INT64_MIN - ns) / billion : sec > (INT64_MAX - ns) / billion)
        __taipan_builtin_error("clock value exceeds i64 nanoseconds", offset);
    return sec * billion + ns;
}

double __taipan_time_time(uint64_t offset) { return seconds(CLOCK_REALTIME, offset); }
int64_t __taipan_time_time_ns(uint64_t offset) { return nanoseconds(CLOCK_REALTIME, offset); }

double __taipan_time_monotonic(uint64_t offset) { return seconds(CLOCK_MONOTONIC, offset); }
int64_t __taipan_time_monotonic_ns(uint64_t offset) { return nanoseconds(CLOCK_MONOTONIC, offset); }

double __taipan_time_perf_counter(uint64_t offset) { return seconds(CLOCK_MONOTONIC, offset); }
int64_t __taipan_time_perf_counter_ns(uint64_t offset) { return nanoseconds(CLOCK_MONOTONIC, offset); }

double __taipan_time_process_time(uint64_t offset) { return seconds(CLOCK_PROCESS_CPUTIME_ID, offset); }
int64_t __taipan_time_process_time_ns(uint64_t offset) { return nanoseconds(CLOCK_PROCESS_CPUTIME_ID, offset); }
