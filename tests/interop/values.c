#include "values.h"
#include <stdlib.h>
struct Handle { int value; };
Handle* create(void) { Handle* result = malloc(sizeof(*result)); result->value = 71; return result; }
int read_handle(Handle* handle) { return handle->value; }
void destroy(Handle* handle) { free(handle); }
void remember(int** destination, int* source) { *destination = source; }
int manual_add(int a, int b) { return a + b; }
bool manual_bool(bool value) { return !value; }
