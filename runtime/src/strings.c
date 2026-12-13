#include "taipan/runtime.h"
#include "strings_internal.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void __taipan_str_error(const char *message) {
    (void)write(STDERR_FILENO, message, strlen(message));
    _Exit(1);
}

char *__taipan_str_alloc(int64_t bytes) {
    if (bytes < 0 || (uint64_t)bytes > SIZE_MAX - sizeof(StringHeader))
        __taipan_str_error("Taipan runtime error: str size overflow\n");
    StringHeader *header = malloc(sizeof(StringHeader) + (bytes ? (size_t)bytes : 1));
    if (!header) __taipan_str_error("Taipan runtime error: str allocation failed\n");
    header->bytes = bytes;
    return (char *)(header + 1);
}

size_t __taipan_str_next(const char *data, int64_t bytes, size_t offset, uint32_t *point) {
    if (bytes < 0 || !taipan_utf8_next(data, (size_t)bytes, &offset, point))
        __taipan_str_error("Taipan runtime error: invalid UTF-8 str\n");
    return offset;
}

void *__taipan_str_from_char(uint32_t point) {
    char text[4];
    const size_t bytes = taipan_utf8_encode(__taipan_char_from_int(point, 0, 0), text);
    char *result = __taipan_str_alloc((int64_t)bytes);
    memcpy(result, text, bytes);
    return result;
}

void *__taipan_str_from_int(uint64_t bits, uint32_t is_signed, uint32_t base) {
    if (base != 2 && base != 8 && base != 10 && base != 16)
        __taipan_str_error("Taipan runtime error: invalid integer format base\n");
    // Signed values arrive sign-extended. Compute the magnitude in unsigned
    // arithmetic so the most negative i64 is representable as well.
    const int negative = is_signed && (bits >> 63);
    uint64_t value = negative ? UINT64_C(0) - bits : bits;
    char text[1 + 2 + 64]; // optional sign, prefix, binary digits
    size_t start = sizeof(text);
    do {
        text[--start] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value);
    if (base != 10) {
        text[--start] = base == 2 ? 'b' : base == 8 ? 'o' : 'x';
        text[--start] = '0';
    }
    if (negative) text[--start] = '-';
    const size_t bytes = sizeof(text) - start;
    char *result = __taipan_str_alloc((int64_t)bytes);
    memcpy(result, text + start, bytes);
    return result;
}

void __taipan_str_free(void *data) { free((StringHeader *)data - 1); }
int64_t __taipan_str_bytes(const void *data) { return ((const StringHeader *)data - 1)->bytes; }

int64_t __taipan_str_len(const char *data, int64_t bytes) {
    if (bytes < 0) __taipan_str_error("Taipan runtime error: invalid str length\n");
    size_t offset = 0;
    int64_t count = 0;
    while (offset < (size_t)bytes) { uint32_t point; offset = __taipan_str_next(data, bytes, offset, &point); ++count; }
    return count;
}

static size_t byte_offset(const char *data, int64_t bytes, int64_t index) {
    size_t offset = 0;
    while (index-- > 0) { uint32_t point; offset = __taipan_str_next(data, bytes, offset, &point); }
    return offset;
}

static int64_t checked_add(int64_t a, int64_t b) {
    if (a < 0 || b < 0 || a > INT64_MAX - b) __taipan_str_error("Taipan runtime error: str size overflow\n");
    return a + b;
}

int32_t __taipan_str_compare(const char *a, int64_t na, const char *b, int64_t nb) {
    const int result = memcmp(a, b, (size_t)(na < nb ? na : nb));
    if (result) return result < 0 ? -1 : 1;
    return na < nb ? -1 : na > nb ? 1 : 0;
}

void *__taipan_str_concat(const char *a, int64_t na, const char *b, int64_t nb) {
    char *result = __taipan_str_alloc(checked_add(na, nb));
    memcpy(result, a, (size_t)na);
    memcpy(result + na, b, (size_t)nb);
    return result;
}

void *__taipan_str_repeat(const char *data, int64_t bytes, int64_t count) {
    if (count <= 0 || bytes == 0) return __taipan_str_alloc(0);
    if (bytes < 0 || count > INT64_MAX / bytes) __taipan_str_error("Taipan runtime error: str size overflow\n");
    char *result = __taipan_str_alloc(bytes * count);
    for (int64_t i = 0; i < count; ++i) memcpy(result + i * bytes, data, (size_t)bytes);
    return result;
}

void *__taipan_str_index(const char *data, int64_t bytes, int64_t index) {
    const int64_t length = __taipan_str_len(data, bytes);
    if (index < 0) index += length;
    if (index < 0 || index >= length) __taipan_str_error("Taipan runtime error: str index out of bounds\n");
    const size_t begin = byte_offset(data, bytes, index);
    uint32_t point;
    const size_t end = __taipan_str_next(data, bytes, begin, &point);
    char *result = __taipan_str_alloc((int64_t)(end - begin));
    memcpy(result, data + begin, end - begin);
    return result;
}

static int64_t slice_bound(int64_t value, int64_t length, int backward) {
    if (value < 0) value += length;
    if (value < 0) return backward ? -1 : 0;
    if (value >= length) return backward ? length - 1 : length;
    return value;
}

void *__taipan_str_slice(const char *data, int64_t bytes, int64_t start, int64_t stop, int64_t step, uint32_t present) {
    const int64_t length = __taipan_str_len(data, bytes);
    if (!(present & 4)) step = 1;
    if (!step) __taipan_str_error("Taipan runtime error: str slice step must not be zero\n");
    const int backward = step < 0;
    start = present & 1 ? slice_bound(start, length, backward) : backward ? length - 1 : 0;
    stop = present & 2 ? slice_bound(stop, length, backward) : backward ? -1 : length;
    if ((uint64_t)length > SIZE_MAX / sizeof(size_t) - 1) __taipan_str_error("Taipan runtime error: str size overflow\n");
    size_t *offsets = malloc(((size_t)length + 1) * sizeof(size_t));
    if (!offsets) __taipan_str_error("Taipan runtime error: str allocation failed\n");
    offsets[0] = 0;
    for (int64_t i = 0; i < length; ++i) { uint32_t point; offsets[i + 1] = __taipan_str_next(data, bytes, offsets[i], &point); }
    int64_t size = 0;
    for (int64_t index = start; backward ? index > stop : index < stop;) {
        size = checked_add(size, (int64_t)(offsets[index + 1] - offsets[index]));
        if ((!backward && index > INT64_MAX - step) || (backward && index < INT64_MIN - step)) break;
        index += step;
    }
    char *result = __taipan_str_alloc(size);
    size_t written = 0;
    for (int64_t index = start; backward ? index > stop : index < stop;) {
        const size_t count = offsets[index + 1] - offsets[index];
        memcpy(result + written, data + offsets[index], count);
        written += count;
        if ((!backward && index > INT64_MAX - step) || (backward && index < INT64_MIN - step)) break;
        index += step;
    }
    free(offsets);
    return result;
}

/* Return the starting scalar index and the half-open byte window. A start
 * beyond the string rejects even an empty needle, unlike an empty slice. */
static int64_t search_window(const char *data, int64_t bytes, int64_t start, int64_t stop,
                             size_t *begin, size_t *end) {
    if (start == 0 && stop == INT64_MAX) {
        *begin = 0;
        *end = (size_t)bytes;
        return 0;
    }
    const int64_t length = __taipan_str_len(data, bytes);
    if (start > length) return -1;
    start = slice_bound(start, length, 0);
    stop = slice_bound(stop, length, 0);
    if (stop < start) return -1;
    *begin = byte_offset(data, bytes, start);
    *end = stop == length ? (size_t)bytes : byte_offset(data, bytes, stop);
    return start;
}

static int64_t find_text(const char *data, int64_t bytes, const char *needle, int64_t size,
                         int64_t start, int64_t stop, int reverse) {
    size_t offset, end;
    const int64_t first = search_window(data, bytes, start, stop, &offset, &end);
    if (first < 0) return -1;
    int64_t match = -1;
    for (int64_t index = first; (uint64_t)size <= end - offset; ++index) {
        if (!memcmp(data + offset, needle, (size_t)size)) {
            if (!reverse) return index;
            match = index;
        }
        if (offset == end) break;
        uint32_t point;
        offset = __taipan_str_next(data, bytes, offset, &point);
    }
    return match;
}

int64_t __taipan_str_find(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop) {
    return find_text(data, bytes, needle, size, start, stop, 0);
}

int64_t __taipan_str_rfind(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop) {
    return find_text(data, bytes, needle, size, start, stop, 1);
}

uint32_t __taipan_str_affix(const char *data, int64_t bytes, const char *affix, int64_t size,
                            int64_t start, int64_t stop, uint32_t suffix) {
    size_t begin, end;
    if (search_window(data, bytes, start, stop, &begin, &end) < 0 || (uint64_t)size > end - begin) return 0;
    const size_t offset = suffix ? end - (size_t)size : begin;
    return !memcmp(data + offset, affix, (size_t)size);
}

/* Non-overlapping matches. For an empty needle, advance by one scalar
 * after each match and include the boundary just past the last scalar. */
static int64_t count_matches(const char *data, int64_t bytes, const char *old, int64_t nold, int64_t maximum) {
    int64_t matches = 0;
    size_t offset = 0;
    while (offset <= (size_t)bytes && matches < maximum) {
        if ((uint64_t)nold <= (size_t)bytes - offset && !memcmp(data + offset, old, (size_t)nold)) {
            ++matches;
            if (nold) { offset += (size_t)nold; continue; }
        }
        if (offset == (size_t)bytes) break;
        uint32_t point;
        offset = __taipan_str_next(data, bytes, offset, &point);
    }
    return matches;
}

int64_t __taipan_str_count(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop) {
    size_t begin, end;
    if (search_window(data, bytes, start, stop, &begin, &end) < 0) return 0;
    return count_matches(data + begin, (int64_t)(end - begin), needle, size, INT64_MAX);
}

void *__taipan_str_replace(const char *data, int64_t bytes, const char *old, int64_t nold, const char *next, int64_t nnext, int64_t count) {
    const int64_t matches = count_matches(data, bytes, old, nold, count < 0 ? INT64_MAX : count);
    int64_t size = bytes;
    if (nnext >= nold) {
        const int64_t extra = nnext - nold;
        if (extra && matches > (INT64_MAX - bytes) / extra) __taipan_str_error("Taipan runtime error: str size overflow\n");
        size += matches * extra;
    } else size -= matches * (nold - nnext);
    char *result = __taipan_str_alloc(size);
    size_t offset = 0;
    size_t written = 0;
    int64_t replaced = 0;
    while (offset <= (size_t)bytes) {
        if (replaced < matches && (uint64_t)nold <= (size_t)bytes - offset && !memcmp(data + offset, old, (size_t)nold)) {
            memcpy(result + written, next, (size_t)nnext); written += (size_t)nnext; ++replaced;
            if (nold) { offset += (size_t)nold; continue; }
        }
        if (offset == (size_t)bytes) break;
        uint32_t point;
        const size_t end = __taipan_str_next(data, bytes, offset, &point);
        memcpy(result + written, data + offset, end - offset); written += end - offset; offset = end;
    }
    return result;
}

