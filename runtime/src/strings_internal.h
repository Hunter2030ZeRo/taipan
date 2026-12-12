#pragma once

#include "taipan/support/utf8.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Private shared representation; implementations live in the basic string object
// so Unicode support does not duplicate allocation and validation helpers.
typedef struct { int64_t bytes; } StringHeader;

void __taipan_vec_reverse_text(void *handle);
int __taipan_str_space(uint32_t point);
void __taipan_str_error(const char *message);
char *__taipan_str_alloc(int64_t bytes);
size_t __taipan_str_next(const char *data, int64_t bytes, size_t offset, uint32_t *point);
