#include "native.h"
#include <cstdlib>
#include <new>
struct TpResource { int32_t value, tag; };
static int32_t created, destroyed, live;
TpResource* tp_resource_create(int32_t value) {
    if (value < 0) return nullptr;
    auto* handle = new (std::nothrow) TpResource{value, value};
    if (handle) { ++created; ++live; }
    return handle;
}
bool tp_resource_valid(TpResource* handle) { return handle != nullptr; }
int32_t tp_resource_read(TpResource* handle) { return handle->value; }
void tp_resource_write(TpResource* handle, int32_t value) { handle->value += value; }
void tp_resource_reset(TpResource* handle, int32_t value) { handle->value = value; }
void tp_resource_destroy(TpResource* handle, int32_t tag) {
    if (!handle || handle->tag != tag || live <= 0) std::abort();
    delete handle; ++destroyed; --live;
}
int32_t tp_resource_live(void) { return live; }
int32_t tp_resource_created(void) { return created; }
int32_t tp_resource_destroyed(void) { return destroyed; }
