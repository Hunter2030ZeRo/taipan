#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

void *__real___taipan_buffer_alloc(int64_t size);
void __real___taipan_buffer_free(void *data);

static void *live[4096];
static size_t count;
static size_t allocations;
static size_t releases;

void *__wrap___taipan_buffer_alloc(int64_t size) {
    void *data = __real___taipan_buffer_alloc(size);
    if (count == 4096) abort();
    live[count++] = data;
    ++allocations;
    return data;
}

void __wrap___taipan_buffer_free(void *data) {
    size_t index = 0;
    while (index < count && live[index] != data) ++index;
    if (index == count) {
        fputs("invalid or duplicate Buffer release\n", stderr);
        abort();
    }
    live[index] = live[--count];
    ++releases;
    __real___taipan_buffer_free(data);
}

__attribute__((destructor)) static void audit_buffers(void) {
    // Exact source allocation count: the path-sensitive optimizations must
    // neither duplicate payloads nor skip frees, including overlapping loop instances.
    if (count || allocations != releases || allocations != 73) {
        fprintf(stderr, "Buffer imbalance: allocations=%zu releases=%zu live=%zu\n", allocations, releases, count);
        abort();
    }
    puts("Buffer resources balanced");
}
