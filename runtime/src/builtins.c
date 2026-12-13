#include "taipan/runtime.h"
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

void __taipan_builtin_empty(uint64_t offset) {
    __taipan_builtin_error("min/max requires a non-empty sequence", offset);
}

void __taipan_builtin_error(const char *message, uint64_t offset) {
    const char prefix[] = "Taipan builtin error: ";
    const char location[] = " at source byte ";
    char digits[21];
    size_t end = sizeof(digits);
    digits[--end] = '\n';
    do { digits[--end] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
    (void)write(STDERR_FILENO, message, strlen(message));
    (void)write(STDERR_FILENO, location, sizeof(location) - 1);
    (void)write(STDERR_FILENO, digits + end, sizeof(digits) - end);
    _Exit(1);
}
