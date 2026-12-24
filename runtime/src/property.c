#include "taipan/runtime.h"
#include <stdlib.h>
#include <unistd.h>

// Hiss passes one argv word per parameter, with two hex digits per byte.
// The empty word is an empty vector. No user code runs on malformed input.
static _Noreturn void invalid_input(void) {
    const char message[] = "invalid property input; run this test with hiss test\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    _Exit(2);
}

static uint64_t decode(const char **text, uint32_t width) {
    if (width != 1 && width != 8 && width != 16 && width != 32 && width != 64) invalid_input();
    uint64_t bits = 0;
    for (unsigned n = width == 1 ? 2 : width / 4; n; --n) {
        char c = *(*text)++;
        if (c >= '0' && c <= '9') bits = bits * 16 + (c - '0');
        else if (c >= 'a' && c <= 'f') bits = bits * 16 + (c - 'a' + 10);
        else invalid_input();
    }
    if (width == 1 && bits > 1) invalid_input();
    return bits;
}

uint64_t __taipan_property_scalar(const char *text, uint32_t width) {
    uint64_t value = decode(&text, width);
    if (*text) invalid_input();
    return value;
}

void *__taipan_property_vector(const char *text, uint32_t width) {
    const unsigned bytes = width == 1 ? 1 : width / 8;
    void *vec = __taipan_vec_create(bytes, TAIPAN_VEC_PLAIN);
    while (*text) {
        uint64_t bits = decode(&text, width);
        unsigned char *slot = __taipan_vec_append(vec);
        // Hosted ELF targets use little-endian scalar storage.
        for (unsigned i = 0; i < bytes; ++i) slot[i] = (unsigned char)(bits >> (8 * i));
    }
    return vec;
}
