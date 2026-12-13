#include "taipan/runtime.h"
#include "strings_internal.h"

// Offsets count bytes from the chosen end. Each field owns its original
// UTF-8 substring; rsplit reverses only the final vector of pointers.
static void append_field(void *parts, const char *data, size_t bytes, size_t start, size_t end, uint32_t reverse) {
    const size_t offset = reverse ? bytes - end : start;
    __taipan_vec_store_text(__taipan_vec_append(parts), data + offset, (int64_t)(end - start));
}

static void split_words(void *parts, const char *data, size_t bytes, int64_t limit, uint32_t reverse) {
    size_t start = SIZE_MAX;
    for (size_t offset = 0; offset < bytes;) {
        const size_t before = offset;
        uint32_t point;
        if (reverse) {
            size_t pos = bytes - offset - 1;
            while (pos && ((unsigned char)data[pos] & 0xc0) == 0x80) --pos;
            __taipan_str_next(data, (int64_t)bytes, pos, &point);
            offset = bytes - pos;
        } else offset = __taipan_str_next(data, (int64_t)bytes, offset, &point);
        if (__taipan_str_space(point)) {
            if (start == SIZE_MAX) continue;
            append_field(parts, data, bytes, start, before, reverse);
            start = SIZE_MAX;
            if (limit > 0) --limit;
        } else if (start == SIZE_MAX) {
            start = before;
            // Python keeps trailing whitespace in the unsplit remainder.
            if (!limit) break;
        }
    }
    if (start != SIZE_MAX) append_field(parts, data, bytes, start, bytes, reverse);
}

void *__taipan_str_split(const char *data, int64_t bytes, const char *sep, int64_t nsep, int64_t maxsplit, uint32_t reverse) {
    if (!nsep) __taipan_str_error("Taipan runtime error: empty separator\n");
    void *parts = __taipan_vec_create(sizeof(char *), TAIPAN_VEC_TEXT);
    if (nsep < 0) {
        split_words(parts, data, (size_t)bytes, maxsplit, reverse);
    } else {
        const size_t length = (size_t)bytes, width = (size_t)nsep;
        size_t start = 0;
        // A valid UTF-8 separator never starts on a continuation byte.
        for (size_t offset = 0; maxsplit && width <= length - offset;) {
            const size_t pos = reverse ? length - offset - width : offset;
            if (memcmp(data + pos, sep, width)) { ++offset; continue; }
            append_field(parts, data, length, start, offset, reverse);
            offset += width;
            start = offset;
            if (maxsplit > 0) --maxsplit;
        }
        append_field(parts, data, length, start, length, reverse);
    }
    if (reverse) __taipan_vec_reverse_text(parts);
    return parts;
}

void *__taipan_str_splitlines(const char *data, int64_t bytes, uint32_t keepends) {
    void *parts = __taipan_vec_create(sizeof(char *), TAIPAN_VEC_TEXT);
    size_t start = 0, offset = 0;
    while (offset < (size_t)bytes) {
        const size_t before = offset;
        uint32_t point;
        offset = __taipan_str_next(data, bytes, offset, &point);
        if ((point >= 0x0a && point <= 0x0d) || (point >= 0x1c && point <= 0x1e)
            || point == 0x85 || point == 0x2028 || point == 0x2029) {
            if (point == '\r' && offset < (size_t)bytes && data[offset] == '\n') ++offset;
            append_field(parts, data, (size_t)bytes, start, keepends ? offset : before, 0);
            start = offset;
        }
    }
    if (start < offset) append_field(parts, data, (size_t)bytes, start, offset, 0);
    return parts;
}
