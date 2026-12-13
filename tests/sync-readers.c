#define _POSIX_C_SOURCE 200809L
#include "taipan/runtime.h"

#include <assert.h>
#include <pthread.h>
#include <unistd.h>

static pthread_barrier_t both;

static void *read_value(void *handle) {
    const int *value = __taipan_sync_lock(handle, 0, 0);
    assert(*value == 42);
    int result = pthread_barrier_wait(&both);
    assert(!result || result == PTHREAD_BARRIER_SERIAL_THREAD);
    __taipan_sync_unlock(handle);
    return NULL;
}

int main(void) {
    alarm(10);
    void *handle = __taipan_sync_create(sizeof(int), 1, 0);
    *(int *)__taipan_sync_data(handle) = 42;
    assert(!pthread_barrier_init(&both, NULL, 2));
    pthread_t other;
    assert(!pthread_create(&other, NULL, read_value, handle));
    read_value(handle);
    assert(!pthread_join(other, NULL));
    assert(!pthread_barrier_destroy(&both));
    __taipan_sync_free(handle);
}
