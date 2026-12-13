#define _POSIX_C_SOURCE 200809L
#include "text_io_internal.h"

int32_t __taipan_io_read_line(char **out) {
    *out = NULL;
    char *line = NULL;
    size_t capacity = 0;
    flockfile(stdin);
    errno = 0;
    const ssize_t length = getline(&line, &capacity, stdin);
    int status = 0;
    if (ferror(stdin) || (length < 0 && !feof(stdin))) {
        status = errno ? errno : EIO;
        clearerr(stdin);
    }
    funlockfile(stdin);
    if (!status) status = import_text(line, length < 0 ? 0 : (size_t)length, out);
    free(line);
    return status;
}

int32_t __taipan_io_read_all(char **out) {
    *out = NULL;
    flockfile(stdin);
    const int status = read_stream(stdin, out);
    if (status) clearerr(stdin);
    funlockfile(stdin);
    return status;
}

/* Use the same streams as print. Keep each payload and its optional
 * newline together when multiple tasks write to the same stream. */
static int output_text(FILE *output, const char *text, int64_t bytes, int newline) {
    flockfile(output);
    int status = write_stream(output, text, bytes);
    if (!status && newline && fputc('\n', output) == EOF) status = errno ? errno : EIO;
    if (status) clearerr(output);
    funlockfile(output);
    return status;
}

int32_t __taipan_io_write(const char *text, int64_t bytes) {
    return output_text(stdout, text, bytes, 0);
}

int32_t __taipan_io_write_line(const char *text, int64_t bytes) {
    return output_text(stdout, text, bytes, 1);
}

int32_t __taipan_io_write_error(const char *text, int64_t bytes) {
    return output_text(stderr, text, bytes, 0);
}

int32_t __taipan_io_flush(void) {
    flockfile(stdout);
    const int status = fflush(stdout) == EOF ? errno : 0;
    if (status) clearerr(stdout);
    funlockfile(stdout);
    return status;
}
