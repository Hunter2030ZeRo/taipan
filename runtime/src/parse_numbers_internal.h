#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static inline void parse_failure(const char *message, uint64_t offset) {
    static const char prefix[] = "Taipan numeric parse error: ";
    static const char location[] = " at source byte ";
    char digits[21]; size_t begin = sizeof(digits);
    digits[--begin] = '\n';
    do { digits[--begin] = (char)('0' + offset % 10); offset /= 10; } while (offset);
    (void)write(STDERR_FILENO, prefix, sizeof(prefix)-1);
    (void)write(STDERR_FILENO, message, strlen(message));
    (void)write(STDERR_FILENO, location, sizeof(location)-1);
    (void)write(STDERR_FILENO, digits + begin, sizeof(digits)-begin);
    _Exit(1);
}
