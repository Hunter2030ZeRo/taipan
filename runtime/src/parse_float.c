#define _GNU_SOURCE
#include "taipan/runtime.h"
#include "taipan/support/numeric_parse.h"
#include "parse_numbers_internal.h"
#include <locale.h>

/* Separate archive object: int(str) does not pull in allocation or strtod. */
double __taipan_parse_float(const char *text, int64_t bytes, uint64_t offset) {
    if (bytes < 0 || (uint64_t)bytes >= SIZE_MAX) parse_failure("invalid string length", offset);
    size_t length = 0;
    if (taipan_parse_float_text(text, (size_t)bytes, NULL, &length))
        parse_failure("invalid numeric string", offset);
    char local[128];
    char *normalized = length < sizeof(local) ? local : malloc(length + 1);
    if (!normalized) parse_failure("float parsing allocation failed", offset);
    (void)taipan_parse_float_text(text, (size_t)bytes, normalized, &length);
    locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!locale) {
        if (normalized != local) free(normalized);
        parse_failure("C numeric locale unavailable", offset);
    }
    char *end = NULL;
    const double result = strtod_l(normalized, &end, locale);
    const int complete = end == normalized + length;
    freelocale(locale);
    if (normalized != local) free(normalized);
    if (!complete) parse_failure("invalid numeric string", offset);
    return result;
}
