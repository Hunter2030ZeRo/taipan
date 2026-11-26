#include "taipan/task.h"

static uintptr_t lock_executor(struct taipan_executor *executor) {
    return executor->lock ? executor->lock(executor->context) : 0;
}

static void unlock_executor(struct taipan_executor *executor, uintptr_t token) {
    if (executor->unlock) executor->unlock(executor->context, token);
}

static void notify_executor(struct taipan_executor *executor, int ready) {
    if (ready && executor->notify) executor->notify(executor->context);
}

/* Called under the provider lock; no task is ever linked twice. */
static void enqueue(struct taipan_executor *executor, struct taipan_task *task) {
    task->state = TAIPAN_TASK_QUEUED;
    task->next = 0;
    if (executor->tail) executor->tail->next = task;
    else executor->head = task;
    executor->tail = task;
}

int __taipan_executor_init(struct taipan_executor *executor,
        taipan_executor_lock lock, taipan_executor_unlock unlock,
        taipan_executor_notify notify, void *context) {
    if (!executor || (!!lock != !!unlock)) return 0;
    executor->head = 0;
    executor->tail = 0;
    executor->lock = lock;
    executor->unlock = unlock;
    executor->notify = notify;
    executor->context = context;
    return 1;
}

int __taipan_task_init(struct taipan_task *task, struct taipan_executor *executor,
        taipan_task_poll poll, void *frame) {
    if (!task || !executor || !poll) return 0;
    task->executor = executor;
    task->next = 0;
    task->poll = poll;
    task->frame = frame;
    task->state = TAIPAN_TASK_NEW;
    task->wake_pending = 0;
    return 1;
}

int __taipan_task_submit(struct taipan_task *task) {
    if (!task || !task->executor) return 0;
    struct taipan_executor *executor = task->executor;
    const uintptr_t token = lock_executor(executor);
    const int fresh = task->state == TAIPAN_TASK_NEW;
    int notify = 0;
    if (fresh) { enqueue(executor, task); notify = 1; }
    unlock_executor(executor, token);
    notify_executor(executor, notify);
    return fresh;
}

int __taipan_task_wake(struct taipan_task *task) {
    if (!task || !task->executor) return 0;
    struct taipan_executor *executor = task->executor;
    const uintptr_t token = lock_executor(executor);
    int accepted = 1, notify = 0;
    switch (task->state) {
    case TAIPAN_TASK_WAITING: enqueue(executor, task); notify = 1; break;
    case TAIPAN_TASK_RUNNING: task->wake_pending = 1; break;
    case TAIPAN_TASK_QUEUED: break;
    default: accepted = 0; break;
    }
    unlock_executor(executor, token);
    notify_executor(executor, notify);
    return accepted;
}

int __taipan_executor_poll_one(struct taipan_executor *executor) {
    if (!executor) return 0;
    uintptr_t token = lock_executor(executor);
    struct taipan_task *task = executor->head;
    if (!task) {
        unlock_executor(executor, token);
        return 0;
    }
    executor->head = task->next;
    if (!executor->head) executor->tail = 0;
    task->next = 0;
    task->state = TAIPAN_TASK_RUNNING;
    task->wake_pending = 0;
    unlock_executor(executor, token);

    const enum taipan_task_poll_result result = task->poll(task, task->frame);

    token = lock_executor(executor);
    int notify = 0;
    if (result == TAIPAN_TASK_COMPLETE) {
        task->state = TAIPAN_TASK_DONE;
        task->wake_pending = 0;
    } else if (task->wake_pending) {
        task->wake_pending = 0;
        enqueue(executor, task);
        notify = 1;
    } else task->state = TAIPAN_TASK_WAITING;
    unlock_executor(executor, token);
    notify_executor(executor, notify);
    return 1;
}

int __taipan_executor_ready(struct taipan_executor *executor) {
    if (!executor) return 0;
    const uintptr_t token = lock_executor(executor);
    const int ready = executor->head != 0;
    unlock_executor(executor, token);
    return ready;
}

int __taipan_task_done(struct taipan_task *task) {
    if (!task || !task->executor) return 0;
    struct taipan_executor *executor = task->executor;
    const uintptr_t token = lock_executor(executor);
    const int done = task->state == TAIPAN_TASK_DONE;
    unlock_executor(executor, token);
    return done;
}
