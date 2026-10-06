#include "taipan/runtime.h"

#include <inttypes.h>
#include <stdio.h>

void __taipan_print(uint32_t kind, int64_t scalar, const char *data, size_t len) {
    switch (kind) {
    case TAIPAN_PRINT_I32:
    case TAIPAN_PRINT_I64:
        fprintf(stdout, "%" PRId64, scalar);
        break;
    case TAIPAN_PRINT_U32:
        fprintf(stdout, "%" PRIu64, (uint64_t)scalar);
        break;
    case TAIPAN_PRINT_BOOL:
        fputs(scalar ? "True" : "False", stdout);
        break;
    case TAIPAN_PRINT_STRING:
        if (len != 0) fwrite(data, 1, len, stdout);
        break;
    default:
        return;
    }
    fputc('\n', stdout);
}
