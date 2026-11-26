#include "taipan/runtime.h"
#include <stdlib.h>
#include <unistd.h>

void __taipan_assert(uint32_t condition, uint64_t source_offset) {
    if (condition) return;
    const char message[] = "Taipan assertion failed at source byte ";
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do {
        digits[--end] = (char)('0' + source_offset % 10);
        source_offset /= 10;
    } while (source_offset);
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}
