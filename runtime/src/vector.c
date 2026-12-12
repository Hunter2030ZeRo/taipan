#include "taipan/runtime.h"
#include "taipan/support/array.h"
#include "strings_internal.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The handle is stable even when the backing allocation moves. Element
// addresses are consumed by the lowering immediately and never escape.
typedef struct {
    unsigned char *data;
    size_t length, capacity, stride;
    int text;
} Vec;

static _Noreturn void vec_error(const char *message) {
    (void)write(STDERR_FILENO, message, strlen(message));
    _Exit(1);
}

void *__taipan_vec_create(uint64_t stride, int32_t text) {
    Vec *v = calloc(1, sizeof(*v));
    if (!v || stride > SIZE_MAX) vec_error("Taipan runtime error: Vec allocation failed\n");
    v->stride = text ? sizeof(char *) : stride ? (size_t)stride : 1;
    v->text = text;
    return v;
}

void __taipan_vec_free(void *handle) {
    Vec *v = handle;
    if (v->text) {
        char **items = (char **)v->data;
        for (size_t i = 0; i < v->length; ++i) __taipan_str_free(items[i]);
    }
    free(v->data);
    free(v);
}

int64_t __taipan_vec_length(const void *handle) {
    return (int64_t)((const Vec *)handle)->length;
}

void *__taipan_vec_append(void *handle) {
    Vec *v = handle;
    if (v->length == v->capacity) {
        const size_t limit = PTRDIFF_MAX / v->stride;
        if (v->length >= limit) vec_error("Taipan runtime error: Vec capacity overflow\n");
        size_t next = v->capacity ? v->capacity * 2 : 4;
        if (next > limit) next = limit;
        void *data = realloc(v->data, next * v->stride);
        if (!data) vec_error("Taipan runtime error: Vec allocation failed\n");
        v->data = data;
        v->capacity = next;
    }
    void *slot = v->data + v->length++ * v->stride;
    if (v->text) *(char **)slot = NULL;
    return slot;
}

void *__taipan_vec_at(void *handle, uint64_t bits, uint32_t width, uint32_t is_signed) {
    Vec *v = handle;
    uint64_t index;
    if (!taipan_array_index(bits, width, is_signed, v->length, &index))
        vec_error("Taipan runtime error: Vec index out of bounds\n");
    return v->data + index * v->stride;
}

void *__taipan_vec_pop(void *handle) {
    Vec *v = handle;
    if (!v->length) vec_error("Taipan runtime error: pop from empty Vec\n");
    return v->data + --v->length * v->stride;
}

static char *copy_text(const char *data, int64_t size) {
    char *copy = __taipan_str_alloc(size);
    if (size) memcpy(copy, data, (size_t)size);
    return copy;
}

void __taipan_vec_store_text(void *slot, const char *data, int64_t bytes) {
    char **item = slot;
    char *copy = copy_text(data, bytes);
    if (*item) __taipan_str_free(*item);
    *item = copy;
}

char *__taipan_vec_load_text(void *slot, int32_t take) {
    char *item = *(char **)slot;
    // Pop transfers ownership. Indexed reads can outlive the vector.
    return take ? item : copy_text(item, __taipan_str_bytes(item));
}
