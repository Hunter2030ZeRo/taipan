#define _POSIX_C_SOURCE 200809L
#include "taipan/executor.h"
#include "taipan/runtime.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Link wrappers audit just this fixture/runtime's explicit bookkeeping calls;
 * libc's internal pthread allocations are not included in these counts. */
void *__real_calloc(size_t, size_t);
void __real_free(void *);
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static atomic_int allocations;
static atomic_int fail_allocation;
static atomic_int created_threads;
static int fail_thread_after = -1;

void *__wrap_calloc(size_t count, size_t size) {
    if (atomic_exchange(&fail_allocation, 0)) return NULL;
    void *value = __real_calloc(count, size);
    if (value) atomic_fetch_add(&allocations, 1);
    return value;
}

void __wrap_free(void *value) {
    if (value) assert(atomic_fetch_sub(&allocations, 1) > 0);
    __real_free(value);
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
        void *(*function)(void *), void *context) {
    const int count = atomic_fetch_add(&created_threads, 1);
    if (fail_thread_after >= 0 && count >= fail_thread_after) return EAGAIN;
    return __real_pthread_create(thread, attributes, function, context);
}

static void add(void *context) { ++*(int *)context; }

struct ordered {
    int id;
    int *next;
    int *order;
    pthread_t thread;
};

static void record(void *context) {
    struct ordered *value = context;
    value->order[(*value->next)++] = value->id;
    value->thread = pthread_self();
}

static void local_test(void) {
    const int threads = atomic_load(&created_threads);
    void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 11);
    int next = 0, order[3] = {0};
    struct ordered contexts[3];
    void *tasks[3];
    for (int i = 0; i < 3; ++i) {
        contexts[i] = (struct ordered){i + 1, &next, order, pthread_self()};
        tasks[i] = __taipan_task_start(executor, record, &contexts[i], 12);
    }
    assert(next == 0); /* submission does not synchronously invoke callbacks */
    for (int i = 2; i >= 0; --i) __taipan_task_join(tasks[i]);
    assert(next == 3);
    for (int i = 0; i < 3; ++i) {
        assert(order[i] == i + 1);
        assert(pthread_equal(contexts[i].thread, pthread_self()));
    }
    int count = 0;
    const int baseline = atomic_load(&allocations);
    for (int i = 0; i < 2000; ++i) {
        void *task = __taipan_task_start(executor, add, &count, 13);
        __taipan_task_join(task);
        assert(atomic_load(&allocations) == baseline);
    }
    assert(count == 2000 && atomic_load(&created_threads) == threads);
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

struct parallel {
    pthread_barrier_t *barrier;
    atomic_int *active;
    atomic_int *peak;
    pthread_t thread;
    int id;
    int result;
};

static void parallel_work(void *context) {
    struct parallel *value = context;
    value->thread = pthread_self();
    const int active = atomic_fetch_add(value->active, 1) + 1;
    int peak = atomic_load(value->peak);
    while (peak < active && !atomic_compare_exchange_weak(value->peak, &peak, active)) {}
    const int status = pthread_barrier_wait(value->barrier);
    assert(status == 0 || status == PTHREAD_BARRIER_SERIAL_THREAD);
    value->result = value->id * 7 + 1;
    atomic_fetch_sub(value->active, 1);
}

static void parallel_test(uint32_t mode, int threads, int jobs) {
    const int started = atomic_load(&created_threads);
    void *executor = __taipan_executor_create(mode, mode == TAIPAN_EXECUTOR_POOL ? threads : 0, 20);
    pthread_barrier_t barrier;
    assert(!pthread_barrier_init(&barrier, NULL, (unsigned)threads));
    atomic_int active = 0, peak = 0;
    struct parallel contexts[32];
    void *tasks[32];
    assert(jobs <= 32);
    for (int i = 0; i < jobs; ++i) {
        contexts[i] = (struct parallel){&barrier, &active, &peak, pthread_self(), i, 0};
        tasks[i] = __taipan_task_start(executor, parallel_work, &contexts[i], 21);
    }
    for (int i = jobs - 1; i >= 0; --i) __taipan_task_join(tasks[i]);
    assert(atomic_load(&peak) == threads && atomic_load(&active) == 0);
    for (int i = 0; i < jobs; ++i) {
        assert(contexts[i].result == i * 7 + 1);
        assert(!pthread_equal(contexts[i].thread, pthread_self()));
        if (i < threads)
            for (int j = 0; j < i; ++j) assert(!pthread_equal(contexts[i].thread, contexts[j].thread));
        else {
            int matched = 0;
            for (int j = 0; j < threads; ++j) matched |= pthread_equal(contexts[i].thread, contexts[j].thread);
            assert(matched);
        }
    }
    assert(atomic_load(&created_threads) == started + threads);
    assert(!pthread_barrier_destroy(&barrier));
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

struct nesting {
    void *executor;
    int depth;
    int *count;
};

static void nested_work(void *context) {
    struct nesting *value = context;
    ++*value->count;
    if (value->depth) {
        struct nesting child = {value->executor, value->depth - 1, value->count};
        void *task = __taipan_task_start(value->executor, nested_work, &child, 31);
        __taipan_task_join(task);
    }
}

static void nested_test(void) {
    void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_POOL, 1, 30);
    int count = 0;
    struct nesting context = {executor, 20, &count};
    void *task = __taipan_task_start(executor, nested_work, &context, 31);
    __taipan_task_join(task);
    assert(count == 21);
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

struct saturation {
    void *executor;
    pthread_barrier_t *barrier;
    int count;
};

static void saturated_parent(void *context) {
    struct saturation *value = context;
    const int status = pthread_barrier_wait(value->barrier);
    assert(status == 0 || status == PTHREAD_BARRIER_SERIAL_THREAD);
    struct nesting nested = {value->executor, 3, &value->count};
    void *task = __taipan_task_start(value->executor, nested_work, &nested, 40);
    __taipan_task_join(task);
}

static void saturated_test(void) {
    void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_POOL, 4, 40);
    pthread_barrier_t barrier;
    assert(!pthread_barrier_init(&barrier, NULL, 4));
    struct saturation contexts[4];
    void *tasks[4];
    for (int i = 0; i < 4; ++i) {
        contexts[i] = (struct saturation){executor, &barrier, 0};
        tasks[i] = __taipan_task_start(executor, saturated_parent, &contexts[i], 41);
    }
    for (int i = 0; i < 4; ++i) {
        __taipan_task_join(tasks[i]);
        assert(contexts[i].count == 4);
    }
    assert(!pthread_barrier_destroy(&barrier));
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

struct crossing {
    void *first;
    void *second;
    int count;
};

static void cross_child(void *context) {
    struct crossing *value = context;
    void *task = __taipan_task_start(value->first, add, &value->count, 52);
    __taipan_task_join(task);
}

static void cross_parent(void *context) {
    struct crossing *value = context;
    void *task = __taipan_task_start(value->second, cross_child, value, 51);
    __taipan_task_join(task);
}

static void cross_test(uint32_t second_mode) {
    void *first = __taipan_executor_create(TAIPAN_EXECUTOR_POOL, 1, 50);
    void *second = __taipan_executor_create(second_mode, second_mode == TAIPAN_EXECUTOR_POOL ? 1 : 0, 50);
    struct crossing context = {first, second, 0};
    void *task = __taipan_task_start(first, cross_parent, &context, 51);
    __taipan_task_join(task);
    assert(context.count == 1);
    __taipan_executor_destroy(second);
    __taipan_executor_destroy(first);
    assert(!atomic_load(&allocations));
}

static void local_nested_parent(void *context) {
    struct crossing *value = context;
    value->second = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 60);
    cross_parent(value);
    __taipan_executor_destroy(value->second);
}

static void nested_local_test(void) {
    void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_POOL, 1, 60);
    struct crossing context = {executor, NULL, 0};
    void *task = __taipan_task_start(executor, local_nested_parent, &context, 61);
    __taipan_task_join(task);
    assert(context.count == 1);
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

static void fast_completion_test(void) {
    void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_POOL, 4, 70);
    const int baseline = atomic_load(&allocations);
    for (int i = 0; i < 4000; ++i) {
        int count = 0;
        void *task = __taipan_task_start(executor, add, &count, 71);
        __taipan_task_join(task);
        assert(count == 1 && atomic_load(&allocations) == baseline);
    }
    __taipan_executor_destroy(executor);
    assert(!atomic_load(&allocations));
}

static void bad_local_access(void *context) { (void)__taipan_task_start(context, add, NULL, 99); }

static void nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    assert(flags >= 0 && !fcntl(fd, F_SETFL, flags | O_NONBLOCK));
}

static void write_last(void *context) {
    int *fds = context;
    __taipan_task_write_byte(fds[1], 42, 80);
    assert(!close(fds[1]));
}

static void drain_pipe(void *context) {
    const int fd = *(int *)context;
    unsigned char bytes[4096];
    ssize_t count;
    do { count = read(fd, bytes, sizeof(bytes)); } while (count > 0);
    assert(count == -1 && errno == EAGAIN);
    assert(__taipan_task_read_byte(fd, 81) == 42);
    assert(__taipan_task_read_byte(fd, 81) == -1);
}

static void wait_eof(void *context) {
    const int fd = *(int *)context;
    __taipan_task_wait_readable(fd, 82);
    assert(__taipan_task_read_byte(fd, 82) == -1);
}

static void close_end(void *context) {
    __taipan_sleep_ms(1, 83);
    assert(!close(*(int *)context));
}

static void nested_read(void *context) {
    void *inner = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 84);
    __taipan_task_join(__taipan_task_start(inner, wait_eof, context, 84));
    __taipan_executor_destroy(inner);
}

static void local_io_test(void) {
    const int threads = atomic_load(&created_threads);
    void *local = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 80);
    int fds[2];
    assert(!pipe(fds));
    nonblocking(fds[0]);
    nonblocking(fds[1]);
    unsigned char data[4096] = {0};
    while (write(fds[1], data, sizeof(data)) > 0) {}
    assert(errno == EAGAIN);
    void *writer = __taipan_task_start(local, write_last, fds, 80);
    void *reader = __taipan_task_start(local, drain_pipe, fds, 81);
    __taipan_task_join(writer);
    __taipan_task_join(reader);
    assert(!close(fds[0]));

    /* Wake all subscribers on HUP, including the nested executor. Exceed the
     * inline poll table and verify that teardown leaves no registration. */
    assert(!pipe(fds));
    nonblocking(fds[0]);
    void *tasks[20];
    for (int i = 0; i < 20; ++i)
        tasks[i] = __taipan_task_start(local, i ? wait_eof : nested_read, fds, 82);
    void *closer = __taipan_task_start(local, close_end, fds + 1, 83);
    for (int i = 0; i < 20; ++i) __taipan_task_join(tasks[i]);
    __taipan_task_join(closer);
    assert(!close(fds[0]));
    __taipan_executor_destroy(local);
    assert(atomic_load(&created_threads) == threads && !atomic_load(&allocations));
}

static void bad_io(void *context) {
    const char *name = context;
    int fds[2];
    assert(!pipe(fds));
    if (!strcmp(name, "blocking")) (void)__taipan_task_read_byte(fds[0], 88);
    if (!strcmp(name, "closed")) {
        nonblocking(fds[1]);
        assert(!close(fds[0]));
        __taipan_task_write_byte(fds[1], 1, 88);
    }
    if (!strcmp(name, "invalid")) {
        assert(!close(fds[0]));
        __taipan_task_wait_readable(fds[0], 88);
    }
    if (!strcmp(name, "delay")) __taipan_sleep_ms(-1, 88);
    abort();
}

static void run_failure(const char *name) {
    if (!strcmp(name, "mode")) (void)__taipan_executor_create(99, 0, 88);
    else if (!strcmp(name, "zero")) (void)__taipan_executor_create(TAIPAN_EXECUTOR_POOL, 0, 88);
    else if (!strcmp(name, "negative")) (void)__taipan_executor_create(TAIPAN_EXECUTOR_POOL, -1, 88);
    else if (!strcmp(name, "workers")) (void)__taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 1, 88);
    else if (!strcmp(name, "huge")) (void)__taipan_executor_create(TAIPAN_EXECUTOR_POOL, INT64_MAX, 88);
    else if (!strcmp(name, "allocation")) {
        atomic_store(&fail_allocation, 1);
        (void)__taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 88);
    } else if (!strcmp(name, "threads")) {
        fail_thread_after = 2;
        (void)__taipan_executor_create(TAIPAN_EXECUTOR_POOL, 4, 88);
    } else if (!strcmp(name, "task-allocation")) {
        void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 88);
        atomic_store(&fail_allocation, 1);
        (void)__taipan_task_start(executor, add, NULL, 88);
    } else if (!strcmp(name, "task-thread")) {
        void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_THREAD, 0, 88);
        fail_thread_after = 0;
        (void)__taipan_task_start(executor, add, NULL, 88);
    } else if (!strcmp(name, "unjoined")) {
        void *executor = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 88);
        int count = 0;
        (void)__taipan_task_start(executor, add, &count, 88);
        __taipan_executor_destroy(executor);
    } else if (!strcmp(name, "blocking") || !strcmp(name, "closed") || !strcmp(name, "invalid") || !strcmp(name, "delay")) {
        void *local = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 88);
        __taipan_task_join(__taipan_task_start(local, bad_io, (void *)name, 88));
    } else if (!strcmp(name, "owner")) {
        void *local = __taipan_executor_create(TAIPAN_EXECUTOR_LOCAL, 0, 88);
        void *thread = __taipan_executor_create(TAIPAN_EXECUTOR_THREAD, 0, 88);
        void *task = __taipan_task_start(thread, bad_local_access, local, 88);
        __taipan_task_join(task);
    }
    abort();
}

int main(int argc, char **argv) {
    if (argc > 1) run_failure(argv[1]);
    /* Outside a local callback even a linked executor must sleep the caller. */
    struct timespec before, after;
    assert(!clock_gettime(CLOCK_MONOTONIC, &before));
    __taipan_sleep_ms(2, 83);
    assert(!clock_gettime(CLOCK_MONOTONIC, &after));
    assert((after.tv_sec - before.tv_sec) * 1000000000LL + after.tv_nsec - before.tv_nsec >= 2000000);
    local_test();
    local_io_test();
    parallel_test(TAIPAN_EXECUTOR_POOL, 4, 32);
    parallel_test(TAIPAN_EXECUTOR_THREAD, 8, 8);
    nested_test();
    saturated_test();
    cross_test(TAIPAN_EXECUTOR_POOL);
    cross_test(TAIPAN_EXECUTOR_THREAD);
    nested_local_test();
    fast_completion_test();
    assert(!atomic_load(&allocations));
    puts("Hosted executor local/pool/thread, worker caps, nested waits and allocation cleanup passed");
    return 0;
}
