#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "taipan/random_time.h"
#include "taipan/runtime.h"

#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

/* SplitMix64. Each OS thread owns one stream. Tasks scheduled on that
 * thread share the stream. This generator is for simulation only. */
static _Thread_local uint64_t state;
static _Thread_local int initialized;

void __taipan_random_seed(int64_t seed) {
    state = (uint64_t)seed;
    initialized = 1;
}

static uint64_t automatic_seed(void) {
    uint64_t seed;
    if (getentropy(&seed, sizeof(seed)) == 0) return seed;
    /* Environments without an entropy provider can still separate starts
     * on different threads, including starts in the same clock tick. */
    static _Atomic uint64_t ticket;
    struct timespec now = {0};
    (void)clock_gettime(CLOCK_REALTIME, &now);
    return ((uint64_t)now.tv_sec << 32) ^ (uint64_t)now.tv_nsec ^ (uint64_t)getpid()
        ^ atomic_fetch_add_explicit(&ticket, UINT64_C(0xd1342543de82ef95), memory_order_relaxed);
}

static uint64_t next_u64(void) {
    if (!initialized) {
        state = automatic_seed();
        initialized = 1;
    }
    state += UINT64_C(0x9e3779b97f4a7c15);
    uint64_t x = state;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

double __taipan_random_random(void) {
    return (double)(next_u64() >> 11) * 0x1p-53;
}

double __taipan_random_uniform(double a, double b) {
    const double t = __taipan_random_random();
    /* Avoid overflowing b - a for finite endpoints of opposite signs. */
    if ((a < 0) != (b < 0)) return (1 - t) * a + t * b;
    return a + (b - a) * t;
}

static uint64_t below(uint64_t bound) {
    /* A zero width encodes all 2^64 values in the inclusive i64 range.
     * Otherwise discard the incomplete residue cycle to avoid modulo bias. */
    if (!bound) return next_u64();
    const uint64_t threshold = -bound % bound;
    uint64_t x;
    do { x = next_u64(); } while (x < threshold);
    return x % bound;
}

static int64_t signed_value(uint64_t bits) {
    return bits <= INT64_MAX ? (int64_t)bits : -1 - (int64_t)(UINT64_MAX - bits);
}

int64_t __taipan_random_randint(int64_t a, int64_t b, uint64_t offset) {
    if (a > b) __taipan_builtin_error("randint requires a <= b", offset);
    const uint64_t width = (uint64_t)b - (uint64_t)a + 1;
    return signed_value((uint64_t)a + below(width));
}

int64_t __taipan_random_randrange(int64_t start, int64_t stop, int64_t step, uint64_t offset) {
    if (!step) __taipan_builtin_error("randrange step must not be zero", offset);
    if (step > 0 ? start >= stop : start <= stop)
        __taipan_builtin_error("randrange requires a non-empty range", offset);

    /* Unsigned differences also cover INT64_MIN steps and spans > INT64_MAX. */
    const uint64_t distance = step > 0 ? (uint64_t)stop - (uint64_t)start : (uint64_t)start - (uint64_t)stop;
    const uint64_t magnitude = step > 0 ? (uint64_t)step : -(uint64_t)step;
    const uint64_t count = 1 + (distance - 1) / magnitude;
    return signed_value((uint64_t)start + below(count) * (uint64_t)step);
}
