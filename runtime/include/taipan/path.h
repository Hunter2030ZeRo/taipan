#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lexical POSIX paths. Strings are length-delimited, including embedded NUL.
 * Each string result is a new owned Taipan string. */
uint32_t __taipan_path_is_absolute(const char *path, int64_t bytes);
char *__taipan_path_join(const char *left, int64_t nleft, const char *right, int64_t nright);
char *__taipan_path_base_name(const char *path, int64_t bytes);
char *__taipan_path_dir_name(const char *path, int64_t bytes);
char *__taipan_path_stem(const char *path, int64_t bytes);
char *__taipan_path_extension(const char *path, int64_t bytes);
char *__taipan_path_normalize(const char *path, int64_t bytes);

#ifdef __cplusplus
}
#endif
