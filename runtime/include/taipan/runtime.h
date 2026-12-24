#pragma once

#include <stddef.h>
#include <stdint.h>
#include "taipan/path.h"
#include "taipan/random_time.h"
#include "taipan/text_io.h"

#ifdef __cplusplus
extern "C" {
#endif

enum TaipanPrintKind {
    TAIPAN_PRINT_I32,
    TAIPAN_PRINT_I64,
    TAIPAN_PRINT_U32,
    TAIPAN_PRINT_BOOL,
    TAIPAN_PRINT_STRING,
    TAIPAN_PRINT_F32,
    TAIPAN_PRINT_F64,
    TAIPAN_PRINT_U64,
    TAIPAN_PRINT_CHAR
};

/* Scalars use scalar; strings use data and their exact byte length. */
void __taipan_print(uint32_t kind, uint64_t scalar, const char *data, size_t len);
uint32_t __taipan_char_from_int(uint64_t bits, uint32_t is_signed, uint64_t source_offset);
uint32_t __taipan_char_from_str(const char *data, int64_t bytes, uint64_t source_offset);
void *__taipan_str_from_char(uint32_t point);
void *__taipan_str_from_int(uint64_t bits, uint32_t is_signed, uint32_t base);
void *__taipan_str_from_float(double value, uint32_t is_f32);
int64_t __taipan_parse_int(const char *text, int64_t bytes, int64_t base, uint64_t offset);
double __taipan_parse_float(const char *text, int64_t bytes, uint64_t offset);
void __taipan_builtin_empty(uint64_t source_offset);
void __taipan_builtin_error(const char *message, uint64_t source_offset);

enum TaipanNumberKind { TAIPAN_SIGNED, TAIPAN_UNSIGNED, TAIPAN_FLOAT };
double __taipan_stats_mean(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset);
double __taipan_stats_median(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset);
double __taipan_stats_variance(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset, uint32_t sample);
double __taipan_stats_stdev(const void *data, int64_t n, int64_t stride, uint32_t kind,
        uint32_t width, uint64_t offset, uint32_t sample);

void __taipan_int_check(uint32_t failed, uint64_t source_offset);
uint64_t __taipan_array_index(uint64_t bits, uint32_t width, uint32_t is_signed, uint64_t length, uint64_t source_offset);
struct taipan_slice_bounds;
void __taipan_slice_normalize(struct taipan_slice_bounds* result, int64_t length, int64_t start,
    int64_t stop, int64_t step, uint32_t flags, uint64_t source_offset);
uint64_t __taipan_slice_index(uint64_t bits, uint32_t width, uint32_t is_signed, uint64_t length, uint64_t source_offset);
uint64_t __taipan_int_binary(uint64_t lhs, uint64_t rhs, uint32_t width, uint32_t is_signed, uint32_t operation, uint64_t source_offset);
uint64_t __taipan_int_convert(uint64_t bits, uint32_t from_width, uint32_t from_signed, uint32_t to_width, uint32_t to_signed, uint64_t source_offset);
uint64_t __taipan_int_from_float(double value, uint32_t width, uint32_t is_signed, uint64_t source_offset);
double __taipan_int_ratio(uint64_t lhs, uint64_t rhs, uint32_t width, uint32_t is_signed, uint64_t source_offset);
void __taipan_check_range_step(int64_t step);
uint64_t __taipan_property_scalar(const char *text, uint32_t width);
void *__taipan_property_vector(const char *text, uint32_t width);
void __taipan_assert(uint32_t condition, uint64_t source_offset);
double __taipan_int_true_divide(int64_t lhs, int64_t rhs, uint64_t source_offset);
int64_t __taipan_int_floor(int64_t lhs, int64_t rhs, uint32_t width, uint32_t remainder, uint64_t source_offset);
void __taipan_check_shift(int64_t count, uint32_t width, uint64_t source_offset);
enum TaipanVecKind { TAIPAN_VEC_PLAIN, TAIPAN_VEC_TEXT, TAIPAN_VEC_NESTED, TAIPAN_VEC_BYTES, TAIPAN_VEC_RECORD };
typedef void (*TaipanVecClone)(void *destination, const void *source);
typedef void (*TaipanVecDrop)(void *element);
char *__taipan_c_string(const char *data, int64_t bytes);
void *__taipan_collection_create(uint64_t width, int32_t text);
void __taipan_collection_free(void *handle);
int64_t __taipan_collection_length(const void *handle);
void *__taipan_collection_insert(void *handle, const void *key, uint64_t size);
void *__taipan_collection_find(void *handle, const void *key, uint64_t size);
void *__taipan_collection_require(void *handle, const void *key, uint64_t size);
int32_t __taipan_collection_remove(void *handle, const void *key, uint64_t size);

void *__taipan_vec_create_record(uint64_t stride, TaipanVecClone clone, TaipanVecDrop drop);
void *__taipan_vec_create(uint64_t stride, int32_t kind);
void *__taipan_vec_clone(const void *handle);
void __taipan_vec_store_vec(void *slot, const void *child);
void *__taipan_vec_copy_bytes(const void *data, int64_t bytes);
void __taipan_vec_store_bytes(void *slot, const void *data, int64_t bytes);
void *__taipan_vec_data(void *handle);
void __taipan_vec_free(void *handle);
int64_t __taipan_vec_length(const void *handle);
int64_t __taipan_storage_capacity(const void *handle);
void __taipan_storage_init(void *handle, int64_t capacity);
void __taipan_storage_reallocate(void *handle, int64_t capacity);
void *__taipan_storage_prepare(void *handle);
void __taipan_storage_commit(void *handle);
void __taipan_storage_release(void *handle);
void *__taipan_vec_prepare_append(void *handle);
void *__taipan_vec_append(void *handle);
void *__taipan_vec_pop(void *handle);
void *__taipan_vec_at(void *handle, uint64_t bits, uint32_t width, uint32_t is_signed);
void __taipan_vec_store_text(void *slot, const char *data, int64_t bytes);
char *__taipan_vec_load_text(void *slot, int32_t take);

void *__taipan_buffer_alloc(int64_t size);
void __taipan_buffer_free(void *data);
void *__taipan_alloc_zeroed(int64_t count, uint64_t stride, uint64_t offset);
void __taipan_alloc_free(void *data);

/* Hosted std.sync handles own the protected value. Only initialization may
 * access it without locking. Lock and unlock use the same handle and thread. */
void *__taipan_sync_create(uint64_t size, int32_t rw, uint64_t offset);
void *__taipan_sync_data(void *handle);
void *__taipan_sync_lock(void *handle, int32_t write, uint64_t offset);
void __taipan_sync_unlock(void *handle);
void __taipan_sync_free(void *handle);

uint32_t __taipan_buffer_read(const void *data, int64_t size, int64_t index);
void __taipan_buffer_write(void *data, int64_t size, int64_t index, uint32_t value);
void __taipan_str_free(void *data);
int64_t __taipan_str_bytes(const void *data);
int64_t __taipan_str_len(const char *data, int64_t bytes);
int32_t __taipan_str_compare(const char *a, int64_t na, const char *b, int64_t nb);
void *__taipan_str_concat(const char *a, int64_t na, const char *b, int64_t nb);
void *__taipan_str_repeat(const char *data, int64_t bytes, int64_t count);
void *__taipan_str_index(const char *data, int64_t bytes, int64_t index);
void *__taipan_str_slice(const char *data, int64_t bytes, int64_t start, int64_t stop, int64_t step, uint32_t present);
int64_t __taipan_str_find(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop);
int64_t __taipan_str_rfind(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop);
void *__taipan_str_split(const char *data, int64_t bytes, const char *sep, int64_t nsep, int64_t maxsplit, uint32_t reverse);
void *__taipan_str_splitlines(const char *data, int64_t bytes, uint32_t keepends);
void *__taipan_str_join(const char *sep, int64_t nsep, const void *handle);
void *__taipan_str_join_slice(const char *sep, int64_t nsep, const void *data, int64_t length, int64_t stride);
int64_t __taipan_str_count(const char *data, int64_t bytes, const char *needle, int64_t size, int64_t start, int64_t stop);
uint32_t __taipan_str_affix(const char *data, int64_t bytes, const char *affix, int64_t size, int64_t start, int64_t stop, uint32_t suffix);
void *__taipan_str_replace(const char *data, int64_t bytes, const char *old, int64_t nold, const char *next, int64_t nnext, int64_t count);
void *__taipan_str_strip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars);
void *__taipan_str_lstrip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars);
void *__taipan_str_rstrip(const char *data, int64_t bytes, const char *chars, int64_t nchar, uint32_t explicit_chars);
enum TaipanStringCase { TAIPAN_STR_LOWER, TAIPAN_STR_UPPER, TAIPAN_STR_CASEFOLD };
void *__taipan_str_case(const char *data, int64_t bytes, uint32_t mode);
enum TaipanStringPredicate {
    TAIPAN_STR_ALPHA, TAIPAN_STR_ALNUM, TAIPAN_STR_ASCII, TAIPAN_STR_DECIMAL, TAIPAN_STR_DIGIT,
    TAIPAN_STR_NUMERIC, TAIPAN_STR_SPACE, TAIPAN_STR_LOWERCASE, TAIPAN_STR_UPPERCASE,
    TAIPAN_STR_TITLE, TAIPAN_STR_PRINTABLE
};
uint32_t __taipan_str_test(const char *data, int64_t bytes, uint32_t predicate);

#ifdef __cplusplus
}
#endif
