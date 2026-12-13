#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void __taipan_random_seed(int64_t seed);
double __taipan_random_random(void);
double __taipan_random_uniform(double a, double b);
int64_t __taipan_random_randint(int64_t a, int64_t b, uint64_t offset);
int64_t __taipan_random_randrange(int64_t start, int64_t stop, int64_t step, uint64_t offset);

double __taipan_time_time(uint64_t offset);
int64_t __taipan_time_time_ns(uint64_t offset);
double __taipan_time_monotonic(uint64_t offset);
int64_t __taipan_time_monotonic_ns(uint64_t offset);
double __taipan_time_perf_counter(uint64_t offset);
int64_t __taipan_time_perf_counter_ns(uint64_t offset);
double __taipan_time_process_time(uint64_t offset);
int64_t __taipan_time_process_time_ns(uint64_t offset);
/* Both waits pause a local task, or the calling thread outside one. */
void __taipan_time_sleep(double seconds, uint64_t offset);
void __taipan_sleep_ms(int64_t delay, uint64_t offset);

#ifdef __cplusplus
}
#endif
