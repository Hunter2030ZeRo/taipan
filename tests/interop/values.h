#pragma once
#include "nested/config.h"
#include <stdbool.h>
typedef int Value;
typedef struct Handle Handle;
enum { ANSWER = 42 };
#define MACRO_ANSWER (42U)
static inline int add(Value a, int b) { return a + b + FOREIGN_OFFSET; }
static inline long long wide(long long value) { return value; }
static inline unsigned int unsigned_value(unsigned int value) { return value; }
static inline float float_value(float value) { return value; }
static inline double real_value(double value) { return value; }
static inline bool bool_value(bool value) { return !value; }
static inline void update(int* value) { *value = 17; }
static inline void update_indirect(int** value) { **value = 23; }
static inline int* identity(int* value) { return value; }
static inline int* external(void) { static int value = 29; return &value; }
Handle* create(void);
int read_handle(Handle* handle);
void destroy(Handle* handle);
void remember(int** destination, int* source);
int variadic(int count, ...);
static inline unsigned long long unsigned_wide(unsigned long long value) { return value; }
struct Record { int value; };
struct Record by_value(struct Record value);
