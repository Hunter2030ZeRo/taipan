#include "taipan/runtime.h"
#include "strings_internal.h"
#include <limits.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>

int __taipan_str_space(uint32_t point) {
    return u_isUWhiteSpace((UChar32)point) || (point >= 0x1c && point <= 0x1f);
}

static int strip_point(uint32_t point, const char *chars, int64_t bytes, uint32_t explicit_chars) {
    if (!explicit_chars) return __taipan_str_space(point);
    size_t offset = 0;
    while (offset < (size_t)bytes) {
        uint32_t candidate;
        offset = __taipan_str_next(chars, bytes, offset, &candidate);
        if (candidate == point) return 1;
    }
    return 0;
}

static void *strip(const char *data, int64_t bytes, const char *chars, int64_t nchar,
                   uint32_t explicit_chars, int left, int right) {
    size_t offset = 0, begin = 0, end = 0;
    while (offset < (size_t)bytes) {
        uint32_t point;
        const size_t next = __taipan_str_next(data, bytes, offset, &point);
        if (!strip_point(point, chars, nchar, explicit_chars)) {
            end = next;
            if (!right) break;
        } else if (left && !end) begin = next;
        offset = next;
    }
    if (!right) end = (size_t)bytes;
    if (end < begin) end = begin;
    char *result = __taipan_str_alloc((int64_t)(end - begin));
    memcpy(result, data + begin, end - begin);
    return result;
}

void *__taipan_str_strip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars) {
    return strip(data, bytes, chars, nchar, explicit_chars, 1, 1);
}

void *__taipan_str_lstrip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars) {
    return strip(data, bytes, chars, nchar, explicit_chars, 1, 0);
}

void *__taipan_str_rstrip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars) {
    return strip(data, bytes, chars, nchar, explicit_chars, 0, 1);
}

uint32_t __taipan_str_test(const char *data, int64_t bytes, uint32_t predicate) {
    if (bytes < 0) __taipan_str_error("Taipan runtime error: invalid str length\n");
    if (!bytes) return predicate == TAIPAN_STR_ASCII || predicate == TAIPAN_STR_PRINTABLE;
    int saw_case = 0, previous_cased = 0;
    size_t offset = 0;
    while (offset < (size_t)bytes) {
        uint32_t point;
        offset = __taipan_str_next(data, bytes, offset, &point);
        const UChar32 c = (UChar32)point;
        switch (predicate) {
        case TAIPAN_STR_ALPHA:
            if (!u_isalpha(c)) return 0;
            break;
        case TAIPAN_STR_ALNUM:
        case TAIPAN_STR_DECIMAL:
        case TAIPAN_STR_DIGIT:
        case TAIPAN_STR_NUMERIC: {
            // Decimal digits are a subset of digits, which are a subset of numeric characters.
            const int32_t number = u_getIntPropertyValue(c, UCHAR_NUMERIC_TYPE);
            if (predicate == TAIPAN_STR_ALNUM && u_isalpha(c)) break;
            if (number == U_NT_NONE) return 0;
            if (predicate == TAIPAN_STR_DECIMAL && number != U_NT_DECIMAL) return 0;
            if (predicate == TAIPAN_STR_DIGIT && number != U_NT_DECIMAL && number != U_NT_DIGIT) return 0;
            break;
        }
        case TAIPAN_STR_ASCII:
            if (point > 0x7f) return 0;
            break;
        case TAIPAN_STR_SPACE:
            if (!__taipan_str_space(point)) return 0;
            break;
        case TAIPAN_STR_LOWERCASE:
        case TAIPAN_STR_UPPERCASE:
        case TAIPAN_STR_TITLE:
            if (!u_hasBinaryProperty(c, UCHAR_CASED)) {
                previous_cased = 0;
                break;
            }
            if (predicate == TAIPAN_STR_LOWERCASE && !u_isULowercase(c)) return 0;
            if (predicate == TAIPAN_STR_UPPERCASE && !u_isUUppercase(c)) return 0;
            if (predicate == TAIPAN_STR_TITLE &&
                (previous_cased ? !u_isULowercase(c) : !(u_isUUppercase(c) || u_istitle(c)))) return 0;
            previous_cased = saw_case = 1;
            break;
        case TAIPAN_STR_PRINTABLE:
            // ASCII space is the only printable separator. Other C* and Z* categories fail.
            if (c != ' ' && (U_GET_GC_MASK(c) & (U_GC_C_MASK | U_GC_Z_MASK))) return 0;
            break;
        default: __taipan_str_error("Taipan runtime error: invalid string predicate\n");
        }
    }
    if (predicate == TAIPAN_STR_LOWERCASE || predicate == TAIPAN_STR_UPPERCASE || predicate == TAIPAN_STR_TITLE)
        return saw_case;
    return 1;
}

static int32_t map_case(UChar *out, int32_t capacity, const UChar *input, int32_t length,
                        uint32_t mode, UErrorCode *error) {
    if (mode == TAIPAN_STR_CASEFOLD) return u_strFoldCase(out, capacity, input, length, U_FOLD_CASE_DEFAULT, error);
    if (mode == TAIPAN_STR_UPPER) return u_strToUpper(out, capacity, input, length, "", error);
    return u_strToLower(out, capacity, input, length, "", error);
}

void *__taipan_str_case(const char *data, int64_t bytes, uint32_t mode) {
    if (bytes < 0 || bytes > INT32_MAX) __taipan_str_error("Taipan runtime error: ICU string size limit\n");
    UErrorCode error = U_ZERO_ERROR;
    int32_t input_length = 0;
    u_strFromUTF8(NULL, 0, &input_length, data, (int32_t)bytes, &error);
    if (error != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(error)) __taipan_str_error("Taipan runtime error: UTF-8 conversion failed\n");
    if (input_length == INT32_MAX) __taipan_str_error("Taipan runtime error: ICU string size limit\n");
    UChar *input = malloc(((size_t)input_length + 1) * sizeof(UChar));
    if (!input) __taipan_str_error("Taipan runtime error: str allocation failed\n");
    error = U_ZERO_ERROR;
    u_strFromUTF8(input, input_length + 1, NULL, data, (int32_t)bytes, &error);
    if (U_FAILURE(error)) __taipan_str_error("Taipan runtime error: UTF-8 conversion failed\n");
    error = U_ZERO_ERROR;
    const int32_t output_length = map_case(NULL, 0, input, input_length, mode, &error);
    if ((error != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(error)) || output_length == INT32_MAX)
        __taipan_str_error("Taipan runtime error: Unicode case conversion failed\n");
    UChar *output = malloc(((size_t)output_length + 1) * sizeof(UChar));
    if (!output) __taipan_str_error("Taipan runtime error: str allocation failed\n");
    error = U_ZERO_ERROR;
    map_case(output, output_length + 1, input, input_length, mode, &error);
    free(input);
    if (U_FAILURE(error)) __taipan_str_error("Taipan runtime error: Unicode case conversion failed\n");
    error = U_ZERO_ERROR;
    int32_t size = 0;
    u_strToUTF8(NULL, 0, &size, output, output_length, &error);
    if (error != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(error)) __taipan_str_error("Taipan runtime error: UTF-8 conversion failed\n");
    char *result = __taipan_str_alloc(size);
    error = U_ZERO_ERROR;
    u_strToUTF8(result, size, NULL, output, output_length, &error);
    free(output);
    if (U_FAILURE(error)) __taipan_str_error("Taipan runtime error: UTF-8 conversion failed\n");
    return result;
}
