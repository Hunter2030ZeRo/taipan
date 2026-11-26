#define _POSIX_C_SOURCE 200809L
#include "taipan/executor.h"
#include "taipan/task.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct hosted_executor {
    struct taipan_executor ready;
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    pthread_t owner;
    pthread_t *workers;
    size_t worker_count;
    size_t live_tasks;
    uint64_t source_offset;
    uint32_t mode;
    int stopping;
};

struct hosted_task {
    struct taipan_task ready;
    struct hosted_executor *executor;
    void (*callback)(void *);
    void *context;
    pthread_t thread;
    int thread_done;
};

/* Only executing callbacks set these. An outside caller must not become an
 * extra pool worker merely by joining a task. Nested callbacks restore them. */
static _Thread_local struct hosted_executor *current_executor;
static _Thread_local struct hosted_task *current_task;
static _Thread_local struct hosted_executor *worker_executor;

static _Noreturn void executor_error(const char *message, uint64_t offset) {
    fprintf(stderr, "Taipan runtime error at byte %llu: %s\n",
        (unsigned long long)offset, message);
    _Exit(1);
}

static void check_thread(int status, struct hosted_executor *executor) {
    if (status) executor_error("Executor platform operation failed", executor->source_offset);
}

static uintptr_t lock_ready(void *context) {
    struct hosted_executor *executor = context;
    check_thread(pthread_mutex_lock(&executor->mutex), executor);
    return 0;
}

static void unlock_ready(void *context, uintptr_t token) {
    (void)token;
    struct hosted_executor *executor = context;
    check_thread(pthread_mutex_unlock(&executor->mutex), executor);
}

static void notify_ready(void *context) {
    struct hosted_executor *executor = context;
    lock_ready(executor);
    check_thread(pthread_cond_broadcast(&executor->changed), executor);
    unlock_ready(executor, 0);
}

static void check_local_owner(struct hosted_executor *executor) {
    if (executor->mode == TAIPAN_EXECUTOR_LOCAL && !pthread_equal(executor->owner, pthread_self()))
        executor_error("local Executor used from another thread", executor->source_offset);
}

static void invoke(struct hosted_task *task) {
    struct hosted_executor *previous_executor = current_executor;
    struct hosted_task *previous_task = current_task;
    current_executor = task->executor;
    current_task = task;
    task->callback(task->context);
    current_task = previous_task;
    current_executor = previous_executor;
}

static enum taipan_task_poll_result poll_task(struct taipan_task *ready, void *context) {
    (void)ready;
    invoke(context);
    return TAIPAN_TASK_COMPLETE;
}

static int poll_one(struct hosted_executor *executor) {
    const int polled = __taipan_executor_poll_one(&executor->ready);
    /* The core's COMPLETE path publishes DONE under mutex and never touches the
     * node after unlocking. A joining caller may already have freed that node.
     * Only the executor may be used here; destroy joins workers before freeing it. */
    if (polled) notify_ready(executor);
    return polled;
}

static void *pool_worker(void *context) {
    struct hosted_executor *executor = context;
    worker_executor = executor;
    for (;;) {
        lock_ready(executor);
        while (!executor->stopping && !executor->ready.head)
            check_thread(pthread_cond_wait(&executor->changed, &executor->mutex), executor);
        const int stopping = executor->stopping;
        unlock_ready(executor, 0);
        if (stopping) { worker_executor = NULL; return NULL; }
        (void)poll_one(executor);
    }
}

static void *dedicated_worker(void *context) {
    struct hosted_task *task = context;
    struct hosted_executor *executor = task->executor;
    invoke(task);
    lock_ready(executor);
    task->thread_done = 1;
    check_thread(pthread_cond_broadcast(&executor->changed), executor);
    unlock_ready(executor, 0);
    return NULL;
}

void *__taipan_executor_create(uint32_t mode, int64_t workers, uint64_t offset) {
    if (mode > TAIPAN_EXECUTOR_THREAD ||
        (mode == TAIPAN_EXECUTOR_POOL ? workers <= 0 : workers != 0))
        executor_error("invalid Executor mode or worker count", offset);
    if (mode == TAIPAN_EXECUTOR_POOL && (uint64_t)workers > SIZE_MAX / sizeof(pthread_t))
        executor_error("Executor worker count is too large", offset);
    struct hosted_executor *executor = calloc(1, sizeof(*executor));
    if (!executor) executor_error("Executor allocation failed", offset);
    executor->source_offset = offset;
    executor->mode = mode;
    executor->owner = pthread_self();
    if (pthread_mutex_init(&executor->mutex, NULL)) {
        free(executor);
        executor_error("Executor mutex initialization failed", offset);
    }
    pthread_condattr_t condition_attributes;
    if (pthread_condattr_init(&condition_attributes)) {
        (void)pthread_mutex_destroy(&executor->mutex);
        free(executor);
        executor_error("Executor condition initialization failed", offset);
    }
    int condition_status = pthread_condattr_setclock(&condition_attributes, CLOCK_MONOTONIC);
    if (!condition_status) condition_status = pthread_cond_init(&executor->changed, &condition_attributes);
    (void)pthread_condattr_destroy(&condition_attributes);
    if (condition_status) {
        (void)pthread_mutex_destroy(&executor->mutex);
        free(executor);
        executor_error("Executor condition initialization failed", offset);
    }
    (void)__taipan_executor_init(&executor->ready, lock_ready, unlock_ready, notify_ready, executor);
    if (mode == TAIPAN_EXECUTOR_POOL) {
        executor->workers = calloc((size_t)workers, sizeof(*executor->workers));
        if (!executor->workers) {
            (void)pthread_cond_destroy(&executor->changed);
            (void)pthread_mutex_destroy(&executor->mutex);
            free(executor);
            executor_error("Executor worker allocation failed", offset);
        }
        for (size_t i = 0; i < (size_t)workers; ++i) {
            if (pthread_create(&executor->workers[i], NULL, pool_worker, executor)) {
                lock_ready(executor);
                executor->stopping = 1;
                check_thread(pthread_cond_broadcast(&executor->changed), executor);
                unlock_ready(executor, 0);
                for (size_t j = 0; j < executor->worker_count; ++j)
                    (void)pthread_join(executor->workers[j], NULL);
                free(executor->workers);
                (void)pthread_cond_destroy(&executor->changed);
                (void)pthread_mutex_destroy(&executor->mutex);
                free(executor);
                executor_error("Executor worker creation failed", offset);
            }
            ++executor->worker_count;
        }
    }
    return executor;
}

void *__taipan_task_start(void *opaque, void (*callback)(void *), void *context, uint64_t offset) {
    struct hosted_executor *executor = opaque;
    if (!executor || !callback) executor_error("invalid Task submission", offset);
    check_local_owner(executor);
    struct hosted_task *task = calloc(1, sizeof(*task));
    if (!task) executor_error("Task allocation failed", offset);
    task->executor = executor;
    task->callback = callback;
    task->context = context;
    lock_ready(executor);
    if (executor->stopping) executor_error("Task submitted to a closed Executor", offset);
    ++executor->live_tasks;
    unlock_ready(executor, 0);
    if (executor->mode == TAIPAN_EXECUTOR_THREAD) {
        if (pthread_create(&task->thread, NULL, dedicated_worker, task)) {
            lock_ready(executor);
            --executor->live_tasks;
            unlock_ready(executor, 0);
            free(task);
            executor_error("Task thread creation failed", offset);
        }
    } else {
        (void)__taipan_task_init(&task->ready, &executor->ready, poll_task, task);
        (void)__taipan_task_submit(&task->ready);
    }
    return task;
}

static int done_locked(struct hosted_task *task) {
    return task->executor->mode == TAIPAN_EXECUTOR_THREAD
        ? task->thread_done : task->ready.state == TAIPAN_TASK_DONE;
}

/* Only used by a worker waiting on a different executor. Rechecking its own
 * queue lets mutually nested pools make progress without borrowing extra OS
 * threads. There is no background polling thread or idle periodic wakeup. */
static void wait_cross_executor(struct hosted_executor *executor) {
    struct timespec until;
    if (clock_gettime(CLOCK_MONOTONIC, &until))
        executor_error("Executor clock query failed", executor->source_offset);
    until.tv_nsec += 10000000;
    if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
    const int status = pthread_cond_timedwait(&executor->changed, &executor->mutex, &until);
    if (status != ETIMEDOUT) check_thread(status, executor);
}

void __taipan_task_join(void *opaque) {
    struct hosted_task *task = opaque;
    if (!task) return;
    struct hosted_executor *executor = task->executor;
    if (task == current_task) executor_error("Task cannot join itself", executor->source_offset);
    check_local_owner(executor);
    /* A local callback may run nested on a pool worker. Preserve that physical
     * worker's ownership even while current_executor refers to the local queue. */
    struct hosted_executor *helper = worker_executor ? worker_executor : current_executor;
    if (executor->mode == TAIPAN_EXECUTOR_LOCAL) helper = executor;
    if (helper && helper->mode == TAIPAN_EXECUTOR_THREAD) helper = NULL;
    lock_ready(executor);
    while (!done_locked(task)) {
        if (helper == executor && executor->ready.head) {
            unlock_ready(executor, 0);
            (void)poll_one(executor);
            lock_ready(executor);
        } else if (helper && helper != executor) {
            unlock_ready(executor, 0);
            const int helped = poll_one(helper);
            lock_ready(executor);
            if (!done_locked(task) && !helped) wait_cross_executor(executor);
        } else check_thread(pthread_cond_wait(&executor->changed, &executor->mutex), executor);
    }
    unlock_ready(executor, 0);
    if (executor->mode == TAIPAN_EXECUTOR_THREAD)
        check_thread(pthread_join(task->thread, NULL), executor);
    lock_ready(executor);
    --executor->live_tasks;
    unlock_ready(executor, 0);
    free(task);
}

void __taipan_executor_destroy(void *opaque) {
    struct hosted_executor *executor = opaque;
    if (!executor) return;
    check_local_owner(executor);
    if (executor == current_executor)
        executor_error("Executor cannot be destroyed by its own running Task", executor->source_offset);
    lock_ready(executor);
    if (executor->live_tasks)
        executor_error("Executor destroyed before all Task handles were joined", executor->source_offset);
    executor->stopping = 1;
    check_thread(pthread_cond_broadcast(&executor->changed), executor);
    unlock_ready(executor, 0);
    for (size_t i = 0; i < executor->worker_count; ++i)
        check_thread(pthread_join(executor->workers[i], NULL), executor);
    free(executor->workers);
    check_thread(pthread_cond_destroy(&executor->changed), executor);
    check_thread(pthread_mutex_destroy(&executor->mutex), executor);
    free(executor);
}
