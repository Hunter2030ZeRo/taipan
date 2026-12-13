#include "taipan/runtime.h"

#include <stdlib.h>

void *__taipan_alloc_zeroed(int64_t count, uint64_t stride, uint64_t offset) {
    if (count < 0 || (stride && (uint64_t)count > PTRDIFF_MAX / stride))
        __taipan_builtin_error("invalid allocation size", offset);
    // Even empty allocations have a distinct, releasable base address.
    size_t bytes = (size_t)count * (size_t)stride;
    void *data = calloc(1, bytes ? bytes : 1);
    if (!data) __taipan_builtin_error("allocation failed", offset);
    return data;
}

void __taipan_alloc_free(void *data) {
    free(data);
}
