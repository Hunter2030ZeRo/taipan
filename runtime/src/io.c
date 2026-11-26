#include "taipan/runtime.h"
#include "taipan/support/utf8.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

void __taipan_check_range_step(int64_t step) {
    if (step == 0) {
        const char message[] = "Taipan runtime error: range step must not be zero\n";
        (void)write(STDERR_FILENO, message, sizeof(message) - 1);
        _Exit(1);
    }
}

void __taipan_print(uint32_t kind, uint64_t scalar, const char *data, size_t len) {
    int64_t signed_scalar;
    memcpy(&signed_scalar, &scalar, sizeof(scalar));
    switch (kind) {
    case TAIPAN_PRINT_I32:
    case TAIPAN_PRINT_I64:
        fprintf(stdout, "%" PRId64, signed_scalar);
        break;
    case TAIPAN_PRINT_U32:
    case TAIPAN_PRINT_U64:
        fprintf(stdout, "%" PRIu64, (uint64_t)scalar);
        break;
    case TAIPAN_PRINT_BOOL:
        fputs(scalar ? "True" : "False", stdout);
        break;
    case TAIPAN_PRINT_CHAR: {
        char text[4];
        const size_t size = taipan_utf8_encode(__taipan_char_from_int(scalar, 0, 0), text);
        fwrite(text, 1, size, stdout);
        break;
    }
    case TAIPAN_PRINT_STRING:
        if (len != 0) fwrite(data, 1, len, stdout);
        break;
    case TAIPAN_PRINT_F32:
    case TAIPAN_PRINT_F64: {
        double value;
        memcpy(&value, &scalar, sizeof(value));
        fprintf(stdout, kind == TAIPAN_PRINT_F32 ? "%.9g" : "%.17g", value);
        break;
    }
    default:
        return;
    }
    fputc('\n', stdout);
}
