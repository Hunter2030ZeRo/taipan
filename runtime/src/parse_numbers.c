#include "taipan/runtime.h"
#include "taipan/support/numeric_parse.h"
#include "parse_numbers_internal.h"

int64_t __taipan_parse_int(const char *text, int64_t bytes, int64_t base, uint64_t offset) {
    if (bytes < 0 || (uint64_t)bytes >= SIZE_MAX) parse_failure("invalid string length", offset);
    int64_t result = 0;
    const int error = taipan_parse_integer_text(text, (size_t)bytes, base, &result);
    if (error) parse_failure(taipan_parse_error_message(error), offset);
    return result;
}
