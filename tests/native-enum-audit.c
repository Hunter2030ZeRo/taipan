#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

static void *pointers[4096];
static size_t alive;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void __real_free(void *pointer);
void *__wrap_malloc(size_t size) {
    void *pointer = __real_malloc(size);
    if (pointer) {
        if (alive == sizeof(pointers) / sizeof(pointers[0])) abort();
        pointers[alive++] = pointer;
    }
    return pointer;
}
void *__wrap_calloc(size_t count, size_t size) {
    void *pointer = __real_calloc(count, size);
    if (pointer) {
        if (alive == sizeof(pointers) / sizeof(pointers[0])) abort();
        pointers[alive++] = pointer;
    }
    return pointer;
}
void __wrap_free(void *pointer) {
    if (!pointer) return;
    for (size_t i = 0; i < alive; ++i) {
        if (pointers[i] != pointer) continue;
        pointers[i] = pointers[--alive];
        __real_free(pointer);
        return;
    }
    fputs("unexpected or duplicate free\n", stderr);
    abort();
}
extern int64_t audit(void);
int main(void) {
    for (int i = 0; i < 100; ++i) {
        if (audit() != 42 || alive) {
            fprintf(stderr, "enum cleanup failed: %zu live allocations\n", alive);
            return 1;
        }
    }
    puts("enum allocation and cleanup audit passed");
    return 0;
}
