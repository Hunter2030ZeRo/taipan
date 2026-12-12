#define _POSIX_C_SOURCE 200809L
#include "taipan/runtime.h"
#include "timer_internal.h"

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* An optional reference lets an ELF program use std.timer alone without
 * extracting the executor, fiber stacks and pthread code from the archive. */
#pragma weak __taipan_try_local_sleep_until

static _Noreturn void timer_error(const char *message, uint64_t offset) {
    fprintf(stderr, "Taipan runtime error at byte %llu: %s\n",
        (unsigned long long)offset, message);
    _Exit(1);
}

uint64_t __taipan_monotonic_ns(uint64_t offset) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) timer_error("monotonic clock query failed", offset);
    return (uint64_t)now.tv_sec * 1000000000 + (uint64_t)now.tv_nsec;
}

void __taipan_sleep_ms(int64_t delay, uint64_t offset) {
    if (delay < 0) timer_error("negative sleep_ms duration", offset);
    uint64_t deadline = 0;
    if (delay) {
        const uint64_t now = __taipan_monotonic_ns(offset);
        /* UINT64_MAX is the executor's no-deadline sentinel. */
        if ((uint64_t)delay > (UINT64_MAX - now - 1) / 1000000)
            timer_error("sleep_ms duration is too large", offset);
        deadline = now + (uint64_t)delay * 1000000;
    }
    if (__taipan_try_local_sleep_until && __taipan_try_local_sleep_until(deadline, offset)) return;
    if (!delay) { (void)sched_yield(); return; }
    const struct timespec until = {(time_t)(deadline / 1000000000), (long)(deadline % 1000000000)};
    int status;
    do { status = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL); } while (status == EINTR);
    if (status) timer_error("sleep_ms failed", offset);
}
