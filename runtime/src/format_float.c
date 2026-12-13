#define _GNU_SOURCE
#include "taipan/runtime.h"
#include "strings_internal.h"
#include <locale.h>
#include <stdio.h>

// Keep hosted formatting out of programs that only convert integers.
// Match print's round-trip precision without touching the process locale.
void *__taipan_str_from_float(double value, uint32_t is_f32) {
    locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!locale) __taipan_str_error("Taipan runtime error: C numeric locale unavailable\n");
    locale_t previous = uselocale(locale);
    if (!previous) __taipan_str_error("Taipan runtime error: C numeric locale unavailable\n");
    char text[64];
    const int bytes = snprintf(text, sizeof(text), is_f32 ? "%.9g" : "%.17g", value);
    if (!uselocale(previous)) __taipan_str_error("Taipan runtime error: cannot restore numeric locale\n");
    freelocale(locale);
    if (bytes < 0 || (size_t)bytes >= sizeof(text))
        __taipan_str_error("Taipan runtime error: float formatting failed\n");
    char *result = __taipan_str_alloc(bytes);
    memcpy(result, text, (size_t)bytes);
    return result;
}
