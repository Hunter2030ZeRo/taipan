#include "taipan/runtime.h"
#include "taipan/support/array.h"
#include "strings_internal.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The handle is stable even when the backing allocation moves. A borrowed
// data pointer is valid only while changes to the vector are excluded.
typedef struct {
    unsigned char *data;
    size_t length, capacity, stride;
    int kind;
    int exact_capacity;
} Vec;

// Only vectors of records with owned fields carry type-specific operations.
typedef struct {
    Vec base;
    TaipanVecClone clone;
    TaipanVecDrop drop;
} RecordVec;

// Buffers and boxes of plain data share this owned slot. Keeping the size
// here lets a recursive vector clone copy boxes without runtime type metadata.
typedef struct {
    void *data;
    int64_t bytes;
} OwnedBytes;

static _Noreturn void vec_error(const char *message) {
    (void)write(STDERR_FILENO, message, strlen(message));
    _Exit(1);
}

void *__taipan_vec_create(uint64_t stride, int32_t kind) {
    Vec *v = calloc(1, kind == TAIPAN_VEC_RECORD ? sizeof(RecordVec) : sizeof(Vec));
    if (!v || stride > SIZE_MAX) vec_error("Taipan runtime error: Vec allocation failed\n");
    v->stride = (kind == TAIPAN_VEC_PLAIN || kind == TAIPAN_VEC_RECORD) ? (stride ? (size_t)stride : 1)
        : kind == TAIPAN_VEC_BYTES ? sizeof(OwnedBytes) : sizeof(void *);
    v->kind = kind;
    return v;
}

void *__taipan_vec_create_record(uint64_t stride, TaipanVecClone clone, TaipanVecDrop drop) {
    RecordVec *v = __taipan_vec_create(stride, TAIPAN_VEC_RECORD);
    v->clone = clone;
    v->drop = drop;
    return v;
}

void __taipan_storage_release(void *handle) {
    Vec *v = handle;
    if (v->kind == TAIPAN_VEC_TEXT) {
        char **items = (char **)v->data;
        for (size_t i = 0; i < v->length; ++i) __taipan_str_free(items[i]);
    } else if (v->kind == TAIPAN_VEC_NESTED) {
        void **items = (void **)v->data;
        for (size_t i = 0; i < v->length; ++i) __taipan_vec_free(items[i]);
    } else if (v->kind == TAIPAN_VEC_BYTES) {
        OwnedBytes *items = (OwnedBytes *)v->data;
        for (size_t i = 0; i < v->length; ++i) __taipan_buffer_free(items[i].data);
    }
    if (v->kind == TAIPAN_VEC_RECORD) {
        const RecordVec *records = handle;
        for (size_t i = 0; i < v->length; ++i) records->drop(v->data + i * v->stride);
    }
    free(v->data);
    v->data = NULL;
    v->length = v->capacity = 0;
}

void __taipan_vec_free(void *handle) {
    __taipan_storage_release(handle);
    free(handle);
}

int64_t __taipan_vec_length(const void *handle) {
    return (int64_t)((const Vec *)handle)->length;
}

void *__taipan_vec_data(void *handle) {
    return ((Vec *)handle)->data;
}

int64_t __taipan_storage_capacity(const void *handle) {
    return (int64_t)((const Vec *)handle)->capacity;
}

static void resize(Vec *v, size_t capacity) {
    if (capacity < v->length) vec_error("Taipan runtime error: capacity below initialized length\n");
    if (capacity > PTRDIFF_MAX / v->stride) vec_error("Taipan runtime error: storage capacity overflow\n");
    if (capacity == v->capacity) return;
    if (!capacity) {
        free(v->data);
        v->data = NULL;
    } else {
        void *data = realloc(v->data, capacity * v->stride);
        if (!data) vec_error("Taipan runtime error: storage allocation failed\n");
        v->data = data;
    }
    v->capacity = capacity;
}

void __taipan_storage_reallocate(void *handle, int64_t capacity) {
    Vec *v = handle;
    if (capacity < 0 || (uint64_t)capacity > SIZE_MAX)
        vec_error("Taipan runtime error: invalid storage capacity\n");
    resize(v, (size_t)capacity);
}

void __taipan_storage_init(void *handle, int64_t capacity) {
    ((Vec *)handle)->exact_capacity = 1;
    __taipan_storage_reallocate(handle, capacity);
}

// Only generated code sees this address. Initialize an empty destination
// for the type-specific store, then publish the slot after that store.
void *__taipan_storage_prepare(void *handle) {
    Vec *v = handle;
    if (v->length >= v->capacity) vec_error("Taipan runtime error: no uninitialized storage slot\n");
    void *slot = v->data + v->length * v->stride;
    if (v->kind == TAIPAN_VEC_TEXT) *(char **)slot = NULL;
    if (v->kind == TAIPAN_VEC_NESTED) *(void **)slot = NULL;
    if (v->kind == TAIPAN_VEC_BYTES) *(OwnedBytes *)slot = (OwnedBytes){0};
    return slot;
}

void __taipan_storage_commit(void *handle) {
    Vec *v = handle;
    if (v->length >= v->capacity) vec_error("Taipan runtime error: invalid storage commit\n");
    ++v->length;
}

void *__taipan_vec_prepare_append(void *handle) {
    Vec *v = handle;
    if (v->length == v->capacity) {
        const size_t limit = PTRDIFF_MAX / v->stride;
        if (v->length >= limit) vec_error("Taipan runtime error: Vec capacity overflow\n");
        const size_t next = v->capacity ? v->capacity * 2 : 4;
        resize(v, next > limit ? limit : next);
    }
    return __taipan_storage_prepare(v);
}

// Keep the original entry point for existing object files and the split
// helper, which immediately fills a zero-initialized text slot.
void *__taipan_vec_append(void *handle) {
    void *slot = __taipan_vec_prepare_append(handle);
    __taipan_storage_commit(handle);
    return slot;
}

void *__taipan_vec_at(void *handle, uint64_t bits, uint32_t width, uint32_t is_signed) {
    Vec *v = handle;
    uint64_t index;
    if (!taipan_array_index(bits, width, is_signed, v->length, &index))
        vec_error(v->exact_capacity ? "Taipan runtime error: Storage index outside the initialized prefix\n"
                                    : "Taipan runtime error: Vec index out of bounds\n");
    return v->data + index * v->stride;
}

void *__taipan_vec_pop(void *handle) {
    Vec *v = handle;
    if (!v->length) vec_error(v->exact_capacity ? "Taipan runtime error: cannot take from empty Storage\n"
                                               : "Taipan runtime error: pop from empty Vec\n");
    return v->data + --v->length * v->stride;
}

static char *copy_text(const char *data, int64_t size) {
    char *copy = __taipan_str_alloc(size);
    if (size) memcpy(copy, data, (size_t)size);
    return copy;
}

void *__taipan_vec_clone(const void *handle) {
    const Vec *v = handle;
    const RecordVec *records = handle;
    if (v->kind == TAIPAN_VEC_RECORD && !records->clone)
        vec_error("Taipan runtime error: cannot clone an owning native record\n");
    Vec *copy = v->kind == TAIPAN_VEC_RECORD
        ? __taipan_vec_create_record(v->stride, records->clone, records->drop)
        : __taipan_vec_create(v->stride, v->kind);
    // Capacity is observable for both Vec and Storage, even when empty.
    copy->exact_capacity = v->exact_capacity;
    resize(copy, v->capacity);
    if (!v->length) return copy;
    const size_t bytes = v->length * v->stride;
    copy->length = v->length;
    if (v->kind == TAIPAN_VEC_TEXT) {
        char **src = (char **)v->data, **dst = (char **)copy->data;
        for (size_t i = 0; i < v->length; ++i)
            dst[i] = copy_text(src[i], __taipan_str_bytes(src[i]));
    } else if (v->kind == TAIPAN_VEC_NESTED) {
        void **src = (void **)v->data, **dst = (void **)copy->data;
        for (size_t i = 0; i < v->length; ++i) dst[i] = __taipan_vec_clone(src[i]);
    } else if (v->kind == TAIPAN_VEC_BYTES) {
        const OwnedBytes *src = (const OwnedBytes *)v->data;
        OwnedBytes *dst = (OwnedBytes *)copy->data;
        for (size_t i = 0; i < v->length; ++i)
            dst[i] = (OwnedBytes){__taipan_vec_copy_bytes(src[i].data, src[i].bytes), src[i].bytes};
    } else if (v->kind == TAIPAN_VEC_RECORD) {
        for (size_t i = 0; i < v->length; ++i)
            records->clone(copy->data + i * v->stride, v->data + i * v->stride);
    } else {
        memcpy(copy->data, v->data, bytes);
    }
    return copy;
}

void __taipan_vec_store_vec(void *slot, const void *child) {
    void **item = slot;
    // The replacement may be borrowed from the old element.
    void *copy = __taipan_vec_clone(child);
    if (*item) __taipan_vec_free(*item);
    *item = copy;
}

void *__taipan_vec_copy_bytes(const void *data, int64_t bytes) {
    void *copy = __taipan_buffer_alloc(bytes);
    if (bytes) memcpy(copy, data, (size_t)bytes);
    return copy;
}

void __taipan_vec_store_bytes(void *slot, const void *data, int64_t bytes) {
    OwnedBytes *item = slot;
    void *copy = __taipan_vec_copy_bytes(data, bytes);
    __taipan_buffer_free(item->data);
    *item = (OwnedBytes){copy, bytes};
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

void __taipan_vec_reverse_text(void *handle) {
    Vec *v = handle;
    char **items = (char **)v->data;
    for (size_t i = 0; i < v->length / 2; ++i) {
        const size_t j = v->length - i - 1;
        char *tmp = items[i];
        items[i] = items[j];
        items[j] = tmp;
    }
}

// Borrow the vector only for this call. Allocate once, without cloning items.
void *__taipan_str_join(const char *sep, int64_t nsep, const void *handle) {
    const Vec *v = handle;
    return __taipan_str_join_slice(sep, nsep, v->data, (int64_t)v->length, 1);
}

void *__taipan_str_join_slice(const char *sep, int64_t nsep, const void *data, int64_t length, int64_t stride) {
    char *const *items = data;
    int64_t total = 0;
    for (int64_t i = 0; i < length; ++i) {
        const int64_t bytes = __taipan_str_bytes(items[i * stride]);
        if (bytes > INT64_MAX - total || (i && nsep > INT64_MAX - total - bytes))
            vec_error("Taipan runtime error: str size overflow\n");
        total += bytes + (i ? nsep : 0);
    }
    char *result = __taipan_str_alloc(total);
    size_t written = 0;
    for (int64_t i = 0; i < length; ++i) {
        if (i && nsep) {
            memcpy(result + written, sep, (size_t)nsep);
            written += (size_t)nsep;
        }
        const char *item = items[i * stride];
        const size_t bytes = (size_t)__taipan_str_bytes(item);
        memcpy(result + written, item, bytes);
        written += bytes;
    }
    return result;
}
