#pragma once

#include "strings_internal.h"
#include "taipan/text_io.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int valid_utf8(const char *data, size_t bytes) {
    size_t offset = 0;
    uint32_t point;
    while (offset < bytes)
        if (!taipan_utf8_next(data, bytes, &offset, &point)) return 0;
    return 1;
}

static inline int import_text(const char *data, size_t bytes, char **out) {
    if (bytes > INT64_MAX) return EOVERFLOW;
    if (!valid_utf8(data, bytes)) return EILSEQ;
    *out = __taipan_str_alloc((int64_t)bytes);
    if (bytes) memcpy(*out, data, bytes);
    return 0;
}

/* Read to EOF without seeking: stdin, pipes and pseudo-files need not have
 * a known size. Validate once at the end so buffer boundaries can split UTF-8. */
static inline int read_bytes(FILE *input, char **out, int64_t *size) {
    size_t used = 0, capacity = 0;
    char *data = NULL;
    int status = 0;
    for (;;) {
        if (used == capacity) {
            if (capacity > INT64_MAX / 2 || capacity > SIZE_MAX / 2) {
                status = EOVERFLOW;
                break;
            }
            capacity = capacity ? capacity * 2 : 4096;
            char *grown = realloc(data, capacity);
            if (!grown) {
                status = ENOMEM;
                break;
            }
            data = grown;
        }
        errno = 0;
        used += fread(data + used, 1, capacity - used, input);
        if (ferror(input)) {
            status = errno ? errno : EIO;
            break;
        }
        if (feof(input)) {
            if (used > INT64_MAX) {
                status = EOVERFLOW;
                break;
            }
            *out = data;
            *size = (int64_t)used;
            return 0;
        }
    }
    free(data);
    return status;
}

static inline int read_stream(FILE *input, char **out) {
    char *data;
    int64_t bytes;
    int status = read_bytes(input, &data, &bytes);
    if (status) return status;
    status = import_text(data, (size_t)bytes, out);
    free(data);
    return status;
}

static inline int write_stream(FILE *output, const char *text, int64_t bytes) {
    if (bytes < 0 || (uint64_t)bytes > SIZE_MAX) return EOVERFLOW;
    errno = 0;
    if (bytes && fwrite(text, 1, (size_t)bytes, output) != (size_t)bytes) return errno ? errno : EIO;
    return ferror(output) ? (errno ? errno : EIO) : 0;
}
