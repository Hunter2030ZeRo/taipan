#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Except for the boolean predicates, return zero or a POSIX error number.
 * Successful text reads transfer an owned Taipan string, even for empty
 * input. On failure *out is NULL. A line includes its LF, if present. */
int32_t __taipan_io_read_line(char **out);
int32_t __taipan_io_read_all(char **out);
int32_t __taipan_io_write(const char *text, int64_t bytes);
int32_t __taipan_io_write_line(const char *text, int64_t bytes);
int32_t __taipan_io_write_error(const char *text, int64_t bytes);
int32_t __taipan_io_flush(void);

typedef struct { char *data; int64_t size; } TaipanFileBytes;
int32_t __taipan_fs_read_bytes(const char *path, int64_t size, TaipanFileBytes *out);
int32_t __taipan_fs_write_bytes(const char *path, int64_t size, const char *data, int64_t bytes);
int32_t __taipan_fs_append_bytes(const char *path, int64_t size, const char *data, int64_t bytes);
int32_t __taipan_fs_read_text(const char *path, int64_t size, char **out);
int32_t __taipan_fs_write_text(const char *path, int64_t size, const char *text, int64_t bytes);
int32_t __taipan_fs_append_text(const char *path, int64_t size, const char *text, int64_t bytes);
int32_t __taipan_fs_current_dir(char **out);
int32_t __taipan_fs_file_size(const char *path, int64_t size, int64_t *out);
int32_t __taipan_fs_make_dir(const char *path, int64_t size);
int32_t __taipan_fs_remove_dir(const char *path, int64_t size);
int32_t __taipan_fs_remove_file(const char *path, int64_t size);
int32_t __taipan_fs_rename(const char *source, int64_t source_size, const char *dest, int64_t dest_size);
uint32_t __taipan_fs_exists(const char *path, int64_t size);
uint32_t __taipan_fs_is_file(const char *path, int64_t size);
uint32_t __taipan_fs_is_dir(const char *path, int64_t size);

#ifdef __cplusplus
}
#endif
