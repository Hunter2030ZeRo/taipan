#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum TaipanPrintKind {
    TAIPAN_PRINT_I32,
    TAIPAN_PRINT_I64,
    TAIPAN_PRINT_U32,
    TAIPAN_PRINT_BOOL,
    TAIPAN_PRINT_STRING
};

/* Scalars use scalar; strings use data and their exact byte length. */
void __taipan_print(uint32_t kind, int64_t scalar, const char *data, size_t len);

#ifdef __cplusplus
}
#endif
