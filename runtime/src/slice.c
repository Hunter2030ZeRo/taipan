#include "taipan/support/slice.h"
#include "taipan/support/array.h"
#include "taipan/runtime.h"
#include <stdlib.h>
#include <unistd.h>

static void slice_error(const char* message, size_t size, uint64_t offset) {
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do { digits[--end] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, message, size);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}

void __taipan_slice_normalize(taipan_slice_bounds* result, int64_t length, int64_t start,
        int64_t stop, int64_t step, uint32_t flags, uint64_t offset) {
    if (taipan_slice_normalize(result, length, start, stop, step, flags)) return;
    const char message[] = "Taipan slice error: step must not be zero at source byte ";
    slice_error(message, sizeof(message) - 1, offset);
}

uint64_t __taipan_slice_index(uint64_t bits, uint32_t width, uint32_t is_signed, uint64_t length, uint64_t offset) {
    uint64_t result;
    if (taipan_array_index(bits, width, is_signed, length, &result)) return result;
    const char message[] = "Taipan slice error: index out of bounds at source byte ";
    slice_error(message, sizeof(message) - 1, offset);
    return 0;
}
