#include "taipan/runtime.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void buffer_error(const char *message) {
    (void)write(STDERR_FILENO, message, strlen(message));
    _Exit(1);
}

void *__taipan_buffer_alloc(int64_t size) {
    if (size < 0 || (uint64_t)size > SIZE_MAX)
        buffer_error("Taipan runtime error: invalid Buffer size\n");
    void *data = calloc(size == 0 ? 1 : (size_t)size, 1);
    if (!data) buffer_error("Taipan runtime error: Buffer allocation failed\n");
    return data;
}

void __taipan_buffer_free(void *data) {
    free(data);
}

uint32_t __taipan_buffer_read(const void *data, int64_t size, int64_t index) {
    if (index < 0 || index >= size)
        buffer_error("Taipan runtime error: Buffer index out of bounds\n");
    return ((const unsigned char *)data)[index];
}

void __taipan_buffer_write(void *data, int64_t size, int64_t index, uint32_t value) {
    if (index < 0 || index >= size)
        buffer_error("Taipan runtime error: Buffer index out of bounds\n");
    if (value > 255) buffer_error("Taipan runtime error: Buffer byte value out of bounds\n");
    ((unsigned char *)data)[index] = (unsigned char)value;
}
