/* Small static Linux provider for AArch64 and RV64GC. No target libc, CRT,
 * thread state or allocator. Checked arithmetic uses the host compiler's
 * shared fixed-width semantics, never host addresses or host libraries. */
#include "taipan/runtime.h"
#include "taipan/support/array.h"
#include "taipan/support/slice.h"
#include "taipan/support/utf8.h"

#if defined(__aarch64__)
static long linux_call(long number, long arg, const void *data, size_t size) {
    register long x0 __asm__("x0") = arg;
    register const void *x1 __asm__("x1") = data;
    register size_t x2 __asm__("x2") = size;
    register long x8 __asm__("x8") = number;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory", "cc");
    return x0;
}
#elif defined(__riscv) && __riscv_xlen == 64
static long linux_call(long number, long arg, const void *data, size_t size) {
    register long a0 __asm__("a0") = arg;
    register const void *a1 __asm__("a1") = data;
    register size_t a2 __asm__("a2") = size;
    register long a7 __asm__("a7") = number;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
    return a0;
}
#else
#error "unsupported Linux syscall ABI"
#endif

static _Noreturn void finish(int status) {
    linux_call(93, status, NULL, 0); /* exit */
    __builtin_unreachable();
}

extern int main(void);
_Noreturn void _start(void) {
    finish(main());
}

static void output(int fd, const char *bytes, size_t count) {
    while (count) {
        const long n = linux_call(64, fd, bytes, count); /* write */
        if (n == -4) continue; /* EINTR */
        if (n <= 0) finish(1);
        bytes += n;
        count -= (size_t)n;
    }
}

static void decimal(int fd, uint64_t value, int negative) {
    char digits[21];
    size_t start = sizeof(digits);
    if (negative) value = 0 - value;
    do { digits[--start] = '0' + value % 10; value /= 10; } while (value);
    if (negative) digits[--start] = '-';
    output(fd, digits + start, sizeof(digits) - start);
}

static _Noreturn void failure(uint64_t offset) {
    static const char message[] = "Taipan runtime error at source byte ";
    output(2, message, sizeof(message) - 1);
    decimal(2, offset, 0);
    output(2, "\n", 1);
    finish(1);
}

void __taipan_print(uint32_t kind, uint64_t bits, const char *data, size_t bytes) {
    switch (kind) {
    case TAIPAN_PRINT_I32: case TAIPAN_PRINT_I64:
        decimal(1, bits, bits >> 63);
        break;
    case TAIPAN_PRINT_U32: case TAIPAN_PRINT_U64:
        decimal(1, bits, 0);
        break;
    case TAIPAN_PRINT_BOOL:
        output(1, bits ? "True" : "False", bits ? 4 : 5);
        break;
    case TAIPAN_PRINT_STRING:
        output(1, data, bytes);
        break;
    case TAIPAN_PRINT_CHAR: {
        char encoded[4];
        const size_t n = taipan_utf8_encode((uint32_t)bits, encoded);
        if (!n) failure(0);
        output(1, encoded, n);
        break;
    }
    default: failure(0);
    }
    output(1, "\n", 1);
}

void __taipan_assert(uint32_t condition, uint64_t offset) { if (!condition) failure(offset); }
void __taipan_int_check(uint32_t failed, uint64_t offset) { if (failed) failure(offset); }
void __taipan_check_range_step(int64_t step) { if (!step) failure(0); }
void __taipan_builtin_empty(uint64_t offset) { failure(offset); }

void __taipan_check_shift(int64_t count, uint32_t width, uint64_t offset) {
    if ((uint64_t)count >= width) failure(offset);
}

uint64_t __taipan_int_binary(uint64_t a, uint64_t b, uint32_t width, uint32_t sign,
                             uint32_t op, uint64_t offset) {
    uint64_t result;
    if (taipan_integer_calculate(op, a, b, width, sign, &result)) failure(offset);
    return result;
}

double __taipan_int_ratio(uint64_t a, uint64_t b, uint32_t width, uint32_t sign, uint64_t offset) {
    double result;
    if (taipan_integer_ratio(a, b, width, sign, &result)) failure(offset);
    return result;
}

uint64_t __taipan_int_convert(uint64_t bits, uint32_t width, uint32_t sign, uint32_t to_width,
                              uint32_t to_sign, uint64_t offset) {
    uint64_t result;
    if (taipan_integer_encode(taipan_integer_magnitude(bits, width, sign),
            taipan_integer_negative(bits, width, sign), to_width, to_sign, &result))
        failure(offset);
    return result;
}

uint64_t __taipan_int_from_float(double value, uint32_t width, uint32_t sign, uint64_t offset) {
    uint64_t result;
    if (taipan_integer_from_float(value, width, sign, &result)) failure(offset);
    return result;
}

uint64_t __taipan_array_index(uint64_t bits, uint32_t width, uint32_t sign,
                              uint64_t length, uint64_t offset) {
    uint64_t index;
    if (!taipan_array_index(bits, width, sign, length, &index)) failure(offset);
    return index;
}

uint64_t __taipan_slice_index(uint64_t bits, uint32_t width, uint32_t sign,
                              uint64_t length, uint64_t offset) {
    return __taipan_array_index(bits, width, sign, length, offset);
}

void __taipan_slice_normalize(taipan_slice_bounds *result, int64_t length, int64_t start,
                               int64_t stop, int64_t step, uint32_t flags, uint64_t offset) {
    if (!taipan_slice_normalize(result, length, start, stop, step, flags)) failure(offset);
}

/* Only immutable static strings are supported. Owned data is never valid. */
void __taipan_str_free(void *data) { if (data) failure(0); }

int64_t __taipan_str_len(const char *data, int64_t bytes) {
    int64_t count = 0;
    for (int64_t i = 0; i < bytes; ++i) count += (data[i] & 0xc0) != 0x80;
    return count;
}

/* LLVM can introduce these when lowering aggregate values. */
void *memcpy(void *dst, const void *src, size_t n) {
    for (size_t i = 0; i < n; ++i) ((unsigned char *)dst)[i] = ((const unsigned char *)src)[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    if ((uintptr_t)dst <= (uintptr_t)src) return memcpy(dst, src, n);
    while (n) { --n; ((unsigned char *)dst)[n] = ((const unsigned char *)src)[n]; }
    return dst;
}

void *memset(void *dst, int byte, size_t n) {
    for (size_t i = 0; i < n; ++i) ((unsigned char *)dst)[i] = (unsigned char)byte;
    return dst;
}
