#pragma once

#include "taipan/support/utf8.h"
#include <stddef.h>
#include <stdint.h>

/* Locale-independent lexical rules shared by frontend and hosted runtime.
 * Unicode 16.0 decimal digit block starts; every block has ten consecutive Nd
 * scalars. Kept here so parsing does not need the ICU Unicode archive. */
static inline int taipan_number_digit(uint32_t point) {
    static const uint32_t starts[] = {
        0x30u, 0x660u, 0x6f0u, 0x7c0u, 0x966u, 0x9e6u, 0xa66u, 0xae6u,
        0xb66u, 0xbe6u, 0xc66u, 0xce6u, 0xd66u, 0xde6u, 0xe50u, 0xed0u,
        0xf20u, 0x1040u, 0x1090u, 0x17e0u, 0x1810u, 0x1946u, 0x19d0u, 0x1a80u,
        0x1a90u, 0x1b50u, 0x1bb0u, 0x1c40u, 0x1c50u, 0xa620u, 0xa8d0u, 0xa900u,
        0xa9d0u, 0xa9f0u, 0xaa50u, 0xabf0u, 0xff10u, 0x104a0u, 0x10d30u, 0x10d40u,
        0x11066u, 0x110f0u, 0x11136u, 0x111d0u, 0x112f0u, 0x11450u, 0x114d0u, 0x11650u,
        0x116c0u, 0x116d0u, 0x116dau, 0x11730u, 0x118e0u, 0x11950u, 0x11bf0u, 0x11c50u,
        0x11d50u, 0x11da0u, 0x11f50u, 0x16130u, 0x16a60u, 0x16ac0u, 0x16b50u, 0x16d70u,
        0x1ccf0u, 0x1d7ceu, 0x1d7d8u, 0x1d7e2u, 0x1d7ecu, 0x1d7f6u, 0x1e140u, 0x1e2f0u,
        0x1e4f0u, 0x1e5f1u, 0x1e950u, 0x1fbf0u
    };
    size_t low = 0, high = sizeof(starts) / sizeof(starts[0]);
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (point < starts[middle]) high = middle;
        else if (point >= starts[middle] + 10) low = middle + 1;
        else return (int)(point - starts[middle]);
    }
    return -1;
}

static inline int taipan_number_space(uint32_t point) {
    return point == 32 || (point >= 9 && point <= 13) || point == 0x85
        || point == 0xa0 || point == 0x1680 || (point >= 0x2000 && point <= 0x200a)
        || point == 0x2028 || point == 0x2029 || point == 0x202f
        || point == 0x205f || point == 0x3000;
}

/* 0 is end, -1 is invalid text, otherwise the normalized ASCII character. */
static inline int taipan_number_next(const char *text, size_t bytes, size_t *offset) {
    if (*offset == bytes) return 0;
    uint32_t point = 0;
    if (!taipan_utf8_next(text, bytes, offset, &point) || point == 0) return -1;
    if (taipan_number_space(point)) return ' ';
    if (point < 128) return (int)point;
    const int digit = taipan_number_digit(point);
    return digit < 0 ? -1 : '0' + digit;
}

static inline int taipan_number_bounds(const char *text, size_t bytes, size_t *begin, size_t *end) {
    size_t offset = 0;
    *begin = bytes; *end = 0;
    while (offset < bytes) {
        const size_t previous = offset;
        const int ch = taipan_number_next(text, bytes, &offset);
        if (ch < 0) return 1;
        if (ch != ' ') {
            if (*begin == bytes) *begin = previous;
            *end = offset;
        }
    }
    return *begin == bytes;
}

enum { TAIPAN_PARSE_OK, TAIPAN_PARSE_INVALID, TAIPAN_PARSE_RANGE, TAIPAN_PARSE_BASE };

static inline int taipan_parse_integer_text(const char *text, size_t bytes, int64_t base, int64_t *result) {
    if (base != 0 && (base < 2 || base > 36)) return TAIPAN_PARSE_BASE;
    size_t begin, end;
    if (taipan_number_bounds(text, bytes, &begin, &end)) return TAIPAN_PARSE_INVALID;
    size_t offset = begin;
    int ch = taipan_number_next(text, end, &offset), negative = 0;
    if (ch == '-' || ch == '+') { negative = ch == '-'; ch = taipan_number_next(text, end, &offset); }
    const int first_zero = ch == '0', auto_base = base == 0;
    int prefixed = 0;
    if (first_zero) {
        size_t look = offset;
        const int prefix = taipan_number_next(text, end, &look);
        const int radix = prefix == 'x' || prefix == 'X' ? 16
            : prefix == 'o' || prefix == 'O' ? 8 : prefix == 'b' || prefix == 'B' ? 2 : 0;
        if (radix && (base == 0 || base == radix)) {
            base = radix; prefixed = 1; offset = look;
            ch = taipan_number_next(text, end, &offset);
            if (ch == '_') ch = taipan_number_next(text, end, &offset);
        }
    }
    if (!base) base = 10;
    const uint64_t limit = negative ? UINT64_C(9223372036854775808) : UINT64_C(9223372036854775807);
    uint64_t value = 0;
    int digits = 0, previous_digit = 0, overflow = 0, nonzero = 0;
    while (ch) {
        const int digit = ch >= '0' && ch <= '9' ? ch - '0'
            : ch >= 'a' && ch <= 'z' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'Z' ? ch - 'A' + 10 : -1;
        if (digit >= 0 && digit < base) {
            digits = 1; previous_digit = 1; nonzero |= digit != 0;
            if (!overflow) {
                if (value > (limit - (uint64_t)digit) / (uint64_t)base) overflow = 1;
                else value = value * (uint64_t)base + (uint64_t)digit;
            }
        } else if (ch == '_' && previous_digit) previous_digit = 0;
        else return TAIPAN_PARSE_INVALID;
        ch = taipan_number_next(text, end, &offset);
    }
    if (!digits || !previous_digit || (auto_base && first_zero && !prefixed && nonzero)) return TAIPAN_PARSE_INVALID;
    if (overflow) return TAIPAN_PARSE_RANGE;
    *result = negative ? (value == UINT64_C(9223372036854775808) ? INT64_MIN : -(int64_t)value) : (int64_t)value;
    return TAIPAN_PARSE_OK;
}

/* Validate the entire float grammar, remove underscores, map Nd to ASCII and
 * trim surrounding whitespace. output may be NULL for a size-only pass. */
static inline int taipan_parse_float_text(const char *text, size_t bytes, char *output, size_t *length) {
    size_t begin, end;
    *length = 0;
    if (taipan_number_bounds(text, bytes, &begin, &end)) return TAIPAN_PARSE_INVALID;
    size_t offset = begin;
    int ch = taipan_number_next(text, end, &offset);
    if (ch == '+' || ch == '-') {
        if (output) output[*length] = (char)ch;
        ++*length; ch = taipan_number_next(text, end, &offset);
    }
    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
        char word[9]; size_t count = 0;
        while (ch && count < sizeof(word)) {
            word[count++] = (char)(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
            ch = taipan_number_next(text, end, &offset);
        }
        if (ch || !((count == 3 && ((word[0]=='i' && word[1]=='n' && word[2]=='f')
                    || (word[0]=='n' && word[1]=='a' && word[2]=='n')))
                || (count == 8 && word[0]=='i' && word[1]=='n' && word[2]=='f' && word[3]=='i'
                    && word[4]=='n' && word[5]=='i' && word[6]=='t' && word[7]=='y'))) return TAIPAN_PARSE_INVALID;
        for (size_t i = 0; i < count; ++i) { if (output) output[*length] = word[i]; ++*length; }
    } else {
        int mantissa_digits = 0, exponent_digits = 0, exponent = 0, dot = 0, previous_digit = 0, underscore = 0;
        while (ch) {
            if (ch >= '0' && ch <= '9') {
                if (exponent) exponent_digits = 1; else mantissa_digits = 1;
                previous_digit = 1; underscore = 0;
            } else if (ch == '_' && previous_digit) {
                previous_digit = 0; underscore = 1;
                ch = taipan_number_next(text, end, &offset); continue;
            } else if (ch == '.' && !dot && !exponent && !underscore) { dot = 1; previous_digit = 0; }
            else if ((ch == 'e' || ch == 'E') && !exponent && mantissa_digits && !underscore) {
                exponent = 1; previous_digit = 0;
                if (output) output[*length] = 'e';
                ++*length;
                ch = taipan_number_next(text, end, &offset);
                if (ch == '+' || ch == '-') {
                    if (output) output[*length] = (char)ch;
                    ++*length; ch = taipan_number_next(text, end, &offset);
                }
                continue;
            } else return TAIPAN_PARSE_INVALID;
            if (output) output[*length] = (char)ch;
            ++*length;
            ch = taipan_number_next(text, end, &offset);
        }
        if (!mantissa_digits || underscore || (exponent && !exponent_digits)) return TAIPAN_PARSE_INVALID;
    }
    if (output) output[*length] = 0;
    return TAIPAN_PARSE_OK;
}

static inline const char *taipan_parse_error_message(int error) {
    return error == TAIPAN_PARSE_BASE ? "int base must be 0 or between 2 and 36"
        : error == TAIPAN_PARSE_RANGE ? "int string result is out of i64 range"
        : "invalid numeric string";
}
