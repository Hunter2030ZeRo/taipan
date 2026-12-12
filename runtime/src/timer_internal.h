#pragma once

#include <stdint.h>

uint64_t __taipan_monotonic_ns(uint64_t offset);
/* Zero is a cooperative yield. Return zero only outside a local callback. */
__attribute__((visibility("hidden")))
int __taipan_try_local_sleep_until(uint64_t deadline, uint64_t offset);
