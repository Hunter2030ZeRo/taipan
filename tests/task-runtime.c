#include "taipan/task.h"
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#define REQUIRE(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); exit(1); \
} } while (0)

struct hooks {
    pthread_mutex_t mutex;
    struct taipan_executor *executor;
    _Atomic unsigned notifications;
};

static uintptr_t provider_lock(void *data) {
    struct hooks *hooks = data;
    REQUIRE(pthread_mutex_lock(&hooks->mutex) == 0);
    return 0x715u;
}

static void provider_unlock(void *data, uintptr_t token) {
    struct hooks *hooks = data;
    REQUIRE(token == 0x715u);
    REQUIRE(pthread_mutex_unlock(&hooks->mutex) == 0);
}

static void provider_notify(void *data) {
    struct hooks *hooks = data;
    /* Reentering the query proves that notification is outside the hook lock. */
    (void)__taipan_executor_ready(hooks->executor);
    atomic_fetch_add(&hooks->notifications, 1);
}

struct step_frame {
    unsigned polls;
    unsigned finish_after;
    unsigned wakes;
    int *trace;
    unsigned *trace_size;
    int identity;
};

static enum taipan_task_poll_result step(struct taipan_task *task, void *data) {
    struct step_frame *frame = data;
    if (frame->trace) frame->trace[(*frame->trace_size)++] = frame->identity;
    ++frame->polls;
    REQUIRE(!__taipan_task_submit(task));
    for (unsigned i = 0; i < frame->wakes; ++i) REQUIRE(__taipan_task_wake(task));
    return frame->polls == frame->finish_after ? TAIPAN_TASK_COMPLETE : TAIPAN_TASK_PENDING;
}

static void lifecycle(void) {
    struct taipan_executor executor;
    struct taipan_task task;
    struct step_frame frame = {.finish_after = 3};
    REQUIRE(!__taipan_executor_init(0, 0, 0, 0, 0));
    REQUIRE(!__taipan_executor_init(&executor, provider_lock, 0, 0, 0));
    REQUIRE(!__taipan_executor_init(&executor, 0, provider_unlock, 0, 0));
    REQUIRE(__taipan_executor_init(&executor, 0, 0, 0, 0));
    REQUIRE(!__taipan_task_init(&task, &executor, 0, &frame));
    REQUIRE(!__taipan_task_init(&task, 0, step, &frame));
    REQUIRE(!__taipan_task_init(0, &executor, step, &frame));
    REQUIRE(__taipan_task_init(&task, &executor, step, &frame));
    REQUIRE(!__taipan_task_wake(&task));
    REQUIRE(!__taipan_task_done(&task));
    REQUIRE(!__taipan_executor_poll_one(&executor));
    REQUIRE(__taipan_task_submit(&task));
    REQUIRE(!__taipan_task_submit(&task));
    REQUIRE(frame.polls == 0);
    for (unsigned i = 0; i < 100; ++i) REQUIRE(__taipan_task_wake(&task));
    REQUIRE(__taipan_executor_poll_one(&executor));
    REQUIRE(frame.polls == 1 && !__taipan_task_done(&task));
    REQUIRE(!__taipan_task_submit(&task));
    REQUIRE(!__taipan_executor_ready(&executor));
    REQUIRE(!__taipan_executor_poll_one(&executor));
    REQUIRE(__taipan_task_wake(&task));
    REQUIRE(__taipan_executor_poll_one(&executor));
    REQUIRE(frame.polls == 2 && !__taipan_task_done(&task));
    REQUIRE(__taipan_task_wake(&task));
    REQUIRE(__taipan_executor_poll_one(&executor));
    REQUIRE(frame.polls == 3 && __taipan_task_done(&task));
    REQUIRE(!__taipan_task_submit(&task));
    REQUIRE(!__taipan_task_wake(&task));
    REQUIRE(!__taipan_executor_poll_one(&executor));
    /* Reuse is allowed only after prior users are quiescent; there are none here. */
    frame.polls = 0;
    frame.finish_after = 1;
    REQUIRE(__taipan_task_init(&task, &executor, step, &frame));
    REQUIRE(__taipan_task_submit(&task));
    REQUIRE(__taipan_executor_poll_one(&executor));
    REQUIRE(__taipan_task_done(&task));
}

static void fairness_and_during_poll(void) {
    struct taipan_executor executor;
    struct taipan_task tasks[3];
    int trace[9];
    unsigned trace_size = 0;
    struct step_frame frames[3];
    struct hooks hooks = {.executor = &executor};
    REQUIRE(pthread_mutex_init(&hooks.mutex, 0) == 0);
    REQUIRE(__taipan_executor_init(&executor, provider_lock, provider_unlock, provider_notify, &hooks));
    for (unsigned i = 0; i < 3; ++i) {
        frames[i] = (struct step_frame){.finish_after = 3, .wakes = 100,
            .trace = trace, .trace_size = &trace_size, .identity = (int)i};
        REQUIRE(__taipan_task_init(&tasks[i], &executor, step, &frames[i]));
        REQUIRE(__taipan_task_submit(&tasks[i]));
    }
    REQUIRE(atomic_load(&hooks.notifications) == 3);
    while (__taipan_executor_poll_one(&executor)) {}
    REQUIRE(trace_size == 9);
    for (unsigned i = 0; i < trace_size; ++i) REQUIRE(trace[i] == (int)(i % 3));
    for (unsigned i = 0; i < 3; ++i) REQUIRE(__taipan_task_done(&tasks[i]));
    REQUIRE(!__taipan_executor_ready(&executor));
    REQUIRE(pthread_mutex_destroy(&hooks.mutex) == 0);
}

struct racing_frame {
    _Atomic unsigned entered;
    _Atomic unsigned release;
    unsigned polls;
};

static enum taipan_task_poll_result racing_step(struct taipan_task *task, void *data) {
    struct racing_frame *frame = data;
    (void)task;
    if (++frame->polls == 2) return TAIPAN_TASK_COMPLETE;
    atomic_store(&frame->entered, 1);
    while (!atomic_load(&frame->release)) sched_yield();
    return TAIPAN_TASK_PENDING;
}

static void *poll_once(void *data) {
    REQUIRE(__taipan_executor_poll_one(data));
    return 0;
}

static void external_wake_during_poll(void) {
    struct taipan_executor executor;
    struct taipan_task task;
    struct racing_frame frame = {0};
    struct hooks hooks = {.executor = &executor};
    REQUIRE(pthread_mutex_init(&hooks.mutex, 0) == 0);
    REQUIRE(__taipan_executor_init(&executor, provider_lock, provider_unlock, provider_notify, &hooks));
    REQUIRE(__taipan_task_init(&task, &executor, racing_step, &frame));
    REQUIRE(__taipan_task_submit(&task));
    pthread_t polling;
    REQUIRE(pthread_create(&polling, 0, poll_once, &executor) == 0);
    while (!atomic_load(&frame.entered)) sched_yield();
    for (unsigned i = 0; i < 100; ++i) REQUIRE(__taipan_task_wake(&task));
    REQUIRE(!__taipan_task_done(&task));
    REQUIRE(!__taipan_executor_poll_one(&executor));
    atomic_store(&frame.release, 1);
    REQUIRE(pthread_join(polling, 0) == 0);
    REQUIRE(frame.polls == 1 && __taipan_executor_ready(&executor));
    REQUIRE(__taipan_executor_poll_one(&executor));
    REQUIRE(frame.polls == 2 && __taipan_task_done(&task));
    REQUIRE(!__taipan_executor_poll_one(&executor));
    REQUIRE(pthread_mutex_destroy(&hooks.mutex) == 0);
}

enum { TASKS = 24, WORKERS = 4, POLLS = 250 };
struct concurrent_frame {
    _Atomic unsigned active;
    unsigned polls;
    _Atomic unsigned *completed;
};
struct worker_context {
    struct taipan_executor *executor;
    _Atomic unsigned *completed;
};

static enum taipan_task_poll_result concurrent_step(struct taipan_task *task, void *data) {
    struct concurrent_frame *frame = data;
    REQUIRE(atomic_fetch_add(&frame->active, 1) == 0);
    ++frame->polls;
    /* Other workers may take the queue lock while this frame is being polled. */
    REQUIRE(__taipan_task_wake(task));
    REQUIRE(__taipan_task_wake(task));
    sched_yield();
    const int done = frame->polls == POLLS;
    REQUIRE(atomic_fetch_sub(&frame->active, 1) == 1);
    if (done) atomic_fetch_add(frame->completed, 1);
    return done ? TAIPAN_TASK_COMPLETE : TAIPAN_TASK_PENDING;
}

static void *worker(void *data) {
    struct worker_context *context = data;
    while (atomic_load(context->completed) != TASKS) {
        if (!__taipan_executor_poll_one(context->executor)) sched_yield();
    }
    return 0;
}

static void concurrent_workers(void) {
    struct taipan_executor executor;
    struct taipan_task tasks[TASKS];
    struct concurrent_frame frames[TASKS];
    _Atomic unsigned completed = 0;
    struct hooks hooks = {.executor = &executor};
    REQUIRE(pthread_mutex_init(&hooks.mutex, 0) == 0);
    REQUIRE(__taipan_executor_init(&executor, provider_lock, provider_unlock, provider_notify, &hooks));
    for (unsigned i = 0; i < TASKS; ++i) {
        frames[i] = (struct concurrent_frame){.completed = &completed};
        REQUIRE(__taipan_task_init(&tasks[i], &executor, concurrent_step, &frames[i]));
        REQUIRE(__taipan_task_submit(&tasks[i]));
    }
    struct worker_context context = {&executor, &completed};
    pthread_t workers[WORKERS];
    for (unsigned i = 0; i < WORKERS; ++i) REQUIRE(pthread_create(&workers[i], 0, worker, &context) == 0);
    for (unsigned i = 0; i < WORKERS; ++i) REQUIRE(pthread_join(workers[i], 0) == 0);
    for (unsigned i = 0; i < TASKS; ++i) {
        REQUIRE(__taipan_task_done(&tasks[i]));
        REQUIRE(frames[i].polls == POLLS && atomic_load(&frames[i].active) == 0);
    }
    REQUIRE(!__taipan_executor_ready(&executor));
    REQUIRE(pthread_mutex_destroy(&hooks.mutex) == 0);
}

int main(void) {
    lifecycle();
    fairness_and_during_poll();
    external_wake_during_poll();
    concurrent_workers();
    puts("task executor lifecycle, wakeup, fairness and concurrent workers passed");
    return 0;
}
