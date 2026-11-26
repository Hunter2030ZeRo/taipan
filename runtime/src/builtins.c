#include "taipan/runtime.h"
#include <stdlib.h>
#include <unistd.h>

void __taipan_builtin_empty(uint64_t offset) {
    const char message[] = "Taipan builtin error: min/max requires a non-empty sequence at source byte ";
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do { digits[--end] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}
