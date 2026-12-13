#define _POSIX_C_SOURCE 200809L
#include "taipan/runtime.h"

#include <pthread.h>
#include <stdlib.h>

struct hosted_lock {
    union {
        pthread_mutex_t mutex;
        pthread_rwlock_t rwlock;
    } native;
    uint64_t offset;
    int rw;
    _Alignas(max_align_t) unsigned char data[];
};

/* Guards cannot nest or suspend. Also catch indirect reentry on the same
 * thread before it can deadlock, including local Executor callbacks. */
static _Thread_local struct hosted_lock *held;

void *__taipan_sync_create(uint64_t size, int32_t rw, uint64_t offset) {
    if (rw != 0 && rw != 1)
        __taipan_builtin_error("invalid lock kind", offset);
    if (size > PTRDIFF_MAX - sizeof(struct hosted_lock))
        __taipan_builtin_error("invalid lock payload size", offset);
    struct hosted_lock *lock = calloc(1, sizeof(*lock) + (size ? (size_t)size : 1));
    if (!lock) __taipan_builtin_error("lock allocation failed", offset);
    lock->rw = rw;
    lock->offset = offset;
    int status = rw ? pthread_rwlock_init(&lock->native.rwlock, NULL)
                    : pthread_mutex_init(&lock->native.mutex, NULL);
    if (status) {
        free(lock);
        __taipan_builtin_error("lock initialization failed", offset);
    }
    return lock;
}

void *__taipan_sync_data(void *handle) {
    struct hosted_lock *lock = handle;
    return lock->data;
}

void *__taipan_sync_lock(void *handle, int32_t write, uint64_t offset) {
    struct hosted_lock *lock = handle;
    if (!lock || (write != 0 && write != 1))
        __taipan_builtin_error("invalid lock operation", offset);
    if (held) __taipan_builtin_error("cannot acquire a nested lock", offset);
    int status;
    if (!lock->rw) status = pthread_mutex_lock(&lock->native.mutex);
    else if (write) status = pthread_rwlock_wrlock(&lock->native.rwlock);
    else status = pthread_rwlock_rdlock(&lock->native.rwlock);
    if (status) __taipan_builtin_error("lock acquisition failed", offset);
    held = lock;
    return lock->data;
}

void __taipan_sync_unlock(void *handle) {
    struct hosted_lock *lock = handle;
    if (!lock || held != lock)
        __taipan_builtin_error("unlock requires the current thread's guard", lock ? lock->offset : 0);
    int status = lock->rw ? pthread_rwlock_unlock(&lock->native.rwlock)
                          : pthread_mutex_unlock(&lock->native.mutex);
    if (status) __taipan_builtin_error("lock release failed", lock->offset);
    held = NULL;
}

void __taipan_sync_free(void *handle) {
    struct hosted_lock *lock = handle;
    if (!lock) return;
    /* The compiler releases the last owner only after all Task joins. */
    if (held == lock) __taipan_builtin_error("cannot destroy a held lock", lock->offset);
    int status = lock->rw ? pthread_rwlock_destroy(&lock->native.rwlock)
                          : pthread_mutex_destroy(&lock->native.mutex);
    if (status) __taipan_builtin_error("lock destruction failed", lock->offset);
    free(lock);
}
