#pragma once
#include <stddef.h>
#include <stdint.h>

static inline int taipan_utf8_next(const char *data, size_t length, size_t *offset, uint32_t *point) {
    if (*offset >= length) return 0;
    const unsigned char first = (unsigned char)data[(*offset)++];
    if (first < 0x80) { *point = first; return 1; }
    unsigned remaining;
    uint32_t value, minimum;
    if (first >= 0xc2 && first <= 0xdf) { remaining = 1; value = first & 31; minimum = 0x80; }
    else if (first >= 0xe0 && first <= 0xef) { remaining = 2; value = first & 15; minimum = 0x800; }
    else if (first >= 0xf0 && first <= 0xf4) { remaining = 3; value = first & 7; minimum = 0x10000; }
    else return 0;
    if (remaining > length - *offset) return 0;
    while (remaining--) {
        const unsigned char next = (unsigned char)data[(*offset)++];
        if ((next & 0xc0) != 0x80) return 0;
        value = (value << 6) | (next & 63);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return 0;
    *point = value;
    return 1;
}

/* Unicode scalar values exclude UTF-16 surrogates. */
static inline int taipan_unicode_scalar_valid(uint64_t point) {
    return point <= 0x10ffff && !(point >= 0xd800 && point <= 0xdfff);
}

static inline size_t taipan_utf8_encode(uint32_t point, char out[4]) {
    if (!taipan_unicode_scalar_valid(point)) return 0;
    if (point < 0x80) { out[0] = (char)point; return 1; }
    if (point < 0x800) {
        out[0] = (char)(0xc0 | (point >> 6)); out[1] = (char)(0x80 | (point & 0x3f)); return 2;
    }
    if (point < 0x10000) {
        out[0] = (char)(0xe0 | (point >> 12)); out[1] = (char)(0x80 | ((point >> 6) & 0x3f));
        out[2] = (char)(0x80 | (point & 0x3f)); return 3;
    }
    out[0] = (char)(0xf0 | (point >> 18)); out[1] = (char)(0x80 | ((point >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((point >> 6) & 0x3f)); out[3] = (char)(0x80 | (point & 0x3f)); return 4;
}
