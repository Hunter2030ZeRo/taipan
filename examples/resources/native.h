#ifndef TAIPAN_RESOURCE_EXAMPLE_H
#define TAIPAN_RESOURCE_EXAMPLE_H
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct TpResource TpResource;
TpResource* tp_resource_create(int32_t value);
bool tp_resource_valid(TpResource* handle);
int32_t tp_resource_read(TpResource* handle);
void tp_resource_write(TpResource* handle, int32_t value);
void tp_resource_reset(TpResource* handle, int32_t value);
void tp_resource_destroy(TpResource* handle, int32_t tag);
int32_t tp_resource_live(void);
int32_t tp_resource_created(void);
int32_t tp_resource_destroyed(void);
#ifdef __cplusplus
}
namespace resource_example { inline int32_t twice(int32_t value) { return value * 2; } }
#endif
#endif
