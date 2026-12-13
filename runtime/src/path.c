#include "taipan/path.h"
#include "strings_internal.h"

static char *copy_part(const char *path, int64_t start, int64_t end) {
    char *result = __taipan_str_alloc(end - start);
    if (end > start) memcpy(result, path + start, (size_t)(end - start));
    return result;
}

uint32_t __taipan_path_is_absolute(const char *path, int64_t bytes) {
    return bytes > 0 && path[0] == '/';
}

char *__taipan_path_join(const char *left, int64_t nleft, const char *right, int64_t nright) {
    if (nleft < 0 || nright < 0) __taipan_str_error("Taipan runtime error: invalid path length\n");
    if (!nleft || __taipan_path_is_absolute(right, nright)) return copy_part(right, 0, nright);
    const int slash = left[nleft - 1] != '/';
    if (nleft > INT64_MAX - nright - slash) __taipan_str_error("Taipan runtime error: path size overflow\n");
    char *result = __taipan_str_alloc(nleft + nright + slash);
    memcpy(result, left, (size_t)nleft);
    if (slash) result[nleft] = '/';
    if (nright) memcpy(result + nleft + slash, right, (size_t)nright);
    return result;
}

static int64_t base_start(const char *path, int64_t bytes) {
    while (bytes > 0 && path[bytes - 1] != '/') --bytes;
    return bytes;
}

char *__taipan_path_base_name(const char *path, int64_t bytes) {
    return copy_part(path, base_start(path, bytes), bytes);
}

char *__taipan_path_dir_name(const char *path, int64_t bytes) {
    const int64_t base = base_start(path, bytes);
    int64_t end = base;
    while (end > 0 && path[end - 1] == '/') --end;
    return copy_part(path, 0, end ? end : base);
}

static int64_t extension_start(const char *path, int64_t base, int64_t bytes) {
    // Leading dots alone never introduce an extension, even in "...hidden".
    while (base < bytes && path[base] == '.') ++base;
    for (int64_t i = bytes; i > base; --i)
        if (path[i - 1] == '.') return i - 1;
    return bytes;
}

char *__taipan_path_stem(const char *path, int64_t bytes) {
    const int64_t base = base_start(path, bytes);
    return copy_part(path, base, extension_start(path, base, bytes));
}

char *__taipan_path_extension(const char *path, int64_t bytes) {
    const int64_t base = base_start(path, bytes);
    return copy_part(path, extension_start(path, base, bytes), bytes);
}

static int64_t prepend(char *end, int64_t used, const char *part, int64_t length) {
    if (used) {
        ++used;
        if (end) end[-used] = '/';
    }
    if (end) memcpy(end - used - length, part, (size_t)length);
    return used + length;
}

// Scan backwards so each ".." can cancel a preceding name without a stack.
// A sizing pass followed by a writing pass needs only the output allocation.
static int64_t normalize(const char *path, int64_t bytes, char *end) {
    int64_t root = 0;
    while (root < bytes && path[root] == '/') ++root;
    int64_t used = 0, parents = 0, cursor = bytes;
    while (cursor > root) {
        if (path[cursor - 1] == '/') {
            --cursor;
            continue;
        }
        const int64_t stop = cursor;
        while (cursor > root && path[cursor - 1] != '/') --cursor;
        const int64_t length = stop - cursor;
        if (length == 1 && path[cursor] == '.') continue;
        if (length == 2 && path[cursor] == '.' && path[cursor + 1] == '.') ++parents;
        else if (parents) --parents;
        else used = prepend(end, used, path + cursor, length);
    }
    if (root) {
        // POSIX permits an implementation-defined meaning for exactly two leading slashes.
        const int prefix = root == 2 ? 2 : 1;
        if (end) memset(end - used - prefix, '/', (size_t)prefix);
        return used + prefix;
    }
    for (int64_t i = 0; i < parents; ++i) used = prepend(end, used, "..", 2);
    return used ? used : prepend(end, 0, ".", 1);
}

char *__taipan_path_normalize(const char *path, int64_t bytes) {
    const int64_t length = normalize(path, bytes, NULL);
    char *result = __taipan_str_alloc(length);
    normalize(path, bytes, result + length);
    return result;
}
