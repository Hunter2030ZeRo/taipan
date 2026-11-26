#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned char live[4096];
static int32_t releases[4096];
static size_t count, released, checked;

static void fail(const char *message) {
    fputs(message, stderr);
    abort();
}

int32_t audit_acquire(int32_t id) {
    if (id < 0 || id >= 4096 || live[id]) fail("invalid resource acquisition\n");
    live[id] = 1;
    ++count;
    return id;
}

void audit_release(int32_t id) {
    if (id < 0 || id >= 4096 || !live[id]) fail("invalid or duplicate release\n");
    if (released == 4096) fail("release log full\n");
    live[id] = 0;
    --count;
    releases[released++] = id;
}

void audit_expect(int32_t id) {
    if (checked == released || releases[checked] != id) {
        fprintf(stderr, "expected release %d, got %d\n", id, checked == released ? -1 : releases[checked]);
        abort();
    }
    ++checked;
}

void audit_live(int32_t expected) {
    if (count != (size_t)expected) {
        fprintf(stderr, "expected %d live resources, got %zu\n", expected, count);
        abort();
    }
}

#ifdef TAIPAN_AUDIT_ALLOCATIONS
static void *pointers[4096];
static size_t allocations;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void __real_free(void *pointer);

static void *allocated(void *pointer) {
    if (pointer) {
        if (allocations == 4096) fail("allocation log full\n");
        pointers[allocations++] = pointer;
    }
    return pointer;
}

void *__wrap_malloc(size_t size) { return allocated(__real_malloc(size)); }
void *__wrap_calloc(size_t count, size_t size) { return allocated(__real_calloc(count, size)); }

void __wrap_free(void *pointer) {
    if (!pointer) return;
    for (size_t i = 0; i < allocations; ++i) {
        if (pointers[i] != pointer) continue;
        pointers[i] = pointers[--allocations];
        __real_free(pointer);
        return;
    }
    fail("invalid or duplicate allocation release\n");
}
#endif

void audit_memory(int32_t expected) {
#ifdef TAIPAN_AUDIT_ALLOCATIONS
    if (allocations != (size_t)expected) {
        fprintf(stderr, "expected %d live allocations, got %zu\n", expected, allocations);
        abort();
    }
#else
    (void)expected;
#endif
}

void audit_finish(void) {
    audit_live(0);
    audit_memory(0);
    if (checked != released) fail("unexpected resource releases\n");
}
