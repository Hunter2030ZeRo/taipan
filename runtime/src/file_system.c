#define _POSIX_C_SOURCE 200809L
#include "text_io_internal.h"
#include "taipan/runtime.h"

#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

/* Taipan strings need a terminator only at the OS boundary. Never silently
 * truncate a path at an embedded NUL or alter a prefix of the intended path. */
static int native_path(const char *path, int64_t size, char *out) {
    if (size < 0) return EINVAL;
    if (size >= PATH_MAX) return ENAMETOOLONG;
    if (size && memchr(path, 0, (size_t)size)) return EINVAL;
    if (!valid_utf8(path, (size_t)size)) return EILSEQ;
    if (size) memcpy(out, path, (size_t)size);
    out[size] = 0;
    return 0;
}

int32_t __taipan_fs_read_text(const char *path, int64_t size, char **out) {
    *out = NULL;
    char name[PATH_MAX];
    int status = native_path(path, size, name);
    if (status) return status;
    FILE *file = fopen(name, "rb");
    if (!file) return errno;
    status = read_stream(file, out);
    if (fclose(file) && !status) {
        status = errno;
        __taipan_str_free(*out);
        *out = NULL;
    }
    return status;
}

int32_t __taipan_fs_read_bytes(const char *path, int64_t size, TaipanFileBytes *out) {
    *out = (TaipanFileBytes){0};
    char name[PATH_MAX];
    int status = native_path(path, size, name);
    if (status) return status;
    FILE *file = fopen(name, "rb");
    if (!file) return errno;
    status = read_bytes(file, &out->data, &out->size);
    if (fclose(file) && !status) {
        status = errno ? errno : EIO;
        free(out->data);
        *out = (TaipanFileBytes){0};
    }
    return status;
}

static int save_bytes(const char *path, int64_t size, const char *text, int64_t bytes, const char *mode) {
    char name[PATH_MAX];
    int status = native_path(path, size, name);
    if (status) return status;
    FILE *file = fopen(name, mode);
    if (!file) return errno;
    status = write_stream(file, text, bytes);
    /* Buffered writes may report errors only while closing the file. */
    if (fclose(file) && !status) status = errno;
    return status;
}

int32_t __taipan_fs_write_text(const char *path, int64_t size, const char *text, int64_t bytes) {
    return save_bytes(path, size, text, bytes, "wb");
}

int32_t __taipan_fs_append_text(const char *path, int64_t size, const char *text, int64_t bytes) {
    return save_bytes(path, size, text, bytes, "ab");
}

int32_t __taipan_fs_write_bytes(const char *path, int64_t size, const char *data, int64_t bytes) {
    return save_bytes(path, size, data, bytes, "wb");
}

int32_t __taipan_fs_append_bytes(const char *path, int64_t size, const char *data, int64_t bytes) {
    return save_bytes(path, size, data, bytes, "ab");
}

int32_t __taipan_fs_current_dir(char **out) {
    *out = NULL;
    for (size_t capacity = 256; ; capacity *= 2) {
        char *path = malloc(capacity);
        if (!path) return ENOMEM;
        const int status = getcwd(path, capacity) ? import_text(path, strlen(path), out) : errno;
        free(path);
        if (status != ERANGE) return status;
        if (capacity > SIZE_MAX / 2) return EOVERFLOW;
    }
}

static int metadata(const char *path, int64_t size, struct stat *info) {
    char name[PATH_MAX];
    const int status = native_path(path, size, name);
    if (status) return status;
    return stat(name, info) ? errno : 0;
}

int32_t __taipan_fs_file_size(const char *path, int64_t size, int64_t *out) {
    struct stat info;
    const int status = metadata(path, size, &info);
    *out = status ? 0 : info.st_size;
    return status;
}

uint32_t __taipan_fs_exists(const char *path, int64_t size) {
    struct stat info;
    return !metadata(path, size, &info);
}

uint32_t __taipan_fs_is_file(const char *path, int64_t size) {
    struct stat info;
    return !metadata(path, size, &info) && S_ISREG(info.st_mode);
}

uint32_t __taipan_fs_is_dir(const char *path, int64_t size) {
    struct stat info;
    return !metadata(path, size, &info) && S_ISDIR(info.st_mode);
}

int32_t __taipan_fs_make_dir(const char *path, int64_t size) {
    char name[PATH_MAX];
    const int status = native_path(path, size, name);
    if (status) return status;
    return mkdir(name, 0777) ? errno : 0;
}

int32_t __taipan_fs_remove_dir(const char *path, int64_t size) {
    char name[PATH_MAX];
    const int status = native_path(path, size, name);
    if (status) return status;
    return rmdir(name) ? errno : 0;
}

int32_t __taipan_fs_remove_file(const char *path, int64_t size) {
    char name[PATH_MAX];
    const int status = native_path(path, size, name);
    if (status) return status;
    return unlink(name) ? errno : 0;
}

int32_t __taipan_fs_rename(const char *source, int64_t source_size, const char *dest, int64_t dest_size) {
    char from[PATH_MAX], to[PATH_MAX];
    int status = native_path(source, source_size, from);
    if (!status) status = native_path(dest, dest_size, to);
    if (status) return status;
    return rename(from, to) ? errno : 0;
}
