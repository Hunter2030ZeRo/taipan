#include "taipan/runtime.h"
#include "taipan/support/utf8.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void character_error(uint64_t offset) {
    char message[160];
    const int size = snprintf(message, sizeof(message),
        "Taipan runtime error: char requires exactly one Unicode scalar value at source byte %" PRIu64 "\n", offset);
    if (size > 0) (void)write(STDERR_FILENO, message, (size_t)size);
    _Exit(1);
}

uint32_t __taipan_char_from_int(uint64_t bits, uint32_t is_signed, uint64_t source_offset) {
    if ((is_signed && (bits >> 63)) || !taipan_unicode_scalar_valid(bits)) character_error(source_offset);
    return (uint32_t)bits;
}

uint32_t __taipan_char_from_str(const char *data, int64_t bytes, uint64_t source_offset) {
    size_t offset = 0;
    uint32_t point = 0;
    if (bytes < 0 || !taipan_utf8_next(data, (size_t)bytes, &offset, &point) || offset != (size_t)bytes)
        character_error(source_offset);
    return point;
}
