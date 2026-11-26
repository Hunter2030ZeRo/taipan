#include "taipan/runtime.h"
#include "strings_internal.h"
#include <limits.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>

static int strip_point(uint32_t point, const char *chars, int64_t bytes, uint32_t explicit_chars) {
    if (!explicit_chars) return u_isUWhiteSpace((UChar32)point) || (point >= 0x1c && point <= 0x1f);
    size_t offset = 0;
    while (offset < (size_t)bytes) {
        uint32_t candidate;
        offset = __taipan_str_next(chars, bytes, offset, &candidate);
        if (candidate == point) return 1;
    }
    return 0;
}

void *__taipan_str_strip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars) {
    size_t offset = 0, begin = 0, end = 0;
    int leading = 1;
    while (offset < (size_t)bytes) {
        uint32_t point;
        const size_t next = __taipan_str_next(data, bytes, offset, &point);
        if (!strip_point(point, chars, nchar, explicit_chars)) { leading = 0; end = next; }
        if (leading) begin = next;
        offset = next;
    }
    if (leading) begin = end = (size_t)bytes;
    char *result = __taipan_str_alloc((int64_t)(end - begin));
    memcpy(result, data + begin, end - begin);
    return result;
}

void *__taipan_str_case(const char *data, int64_t bytes, uint32_t upper) {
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
    const int32_t output_length = upper ? u_strToUpper(NULL, 0, input, input_length, "", &error)
                                        : u_strToLower(NULL, 0, input, input_length, "", &error);
    if ((error != U_BUFFER_OVERFLOW_ERROR && U_FAILURE(error)) || output_length == INT32_MAX)
        __taipan_str_error("Taipan runtime error: Unicode case conversion failed\n");
    UChar *output = malloc(((size_t)output_length + 1) * sizeof(UChar));
    if (!output) __taipan_str_error("Taipan runtime error: str allocation failed\n");
    error = U_ZERO_ERROR;
    if (upper) u_strToUpper(output, output_length + 1, input, input_length, "", &error);
    else u_strToLower(output, output_length + 1, input, input_length, "", &error);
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
