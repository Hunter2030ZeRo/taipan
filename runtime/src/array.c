#include "taipan/runtime.h"
#include "taipan/support/array.h"
#include <stdlib.h>
#include <unistd.h>

uint64_t __taipan_array_index(uint64_t bits, uint32_t width, uint32_t is_signed, uint64_t length, uint64_t offset) {
    uint64_t result;
    if (taipan_array_index(bits, width, is_signed, length, &result)) return result;
    const char message[] = "Taipan array error: index out of bounds at source byte ";
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do { digits[--end] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}
