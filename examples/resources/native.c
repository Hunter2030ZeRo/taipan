#include "native.h"
#include <stdlib.h>
#include <stdio.h>
struct TpResource { int32_t value, tag; };
static int32_t created, destroyed, live;
TpResource* tp_resource_create(int32_t value) {
    if (value < 0) return NULL;
    TpResource* handle = malloc(sizeof(*handle));
    if (!handle) abort();
    handle->value = handle->tag = value;
    ++created; ++live;
    return handle;
}
bool tp_resource_valid(TpResource* handle) { return handle != NULL; }
int32_t tp_resource_read(TpResource* handle) { return handle->value; }
void tp_resource_write(TpResource* handle, int32_t value) { handle->value += value; }
void tp_resource_reset(TpResource* handle, int32_t value) { handle->value = value; }
void tp_resource_destroy(TpResource* handle, int32_t tag) {
    if (!handle || handle->tag != tag || live <= 0) { fputs("invalid resource release\n", stderr); abort(); }
    free(handle); ++destroyed; --live;
}
int32_t tp_resource_live(void) { return live; }
int32_t tp_resource_created(void) { return created; }
int32_t tp_resource_destroyed(void) { return destroyed; }
