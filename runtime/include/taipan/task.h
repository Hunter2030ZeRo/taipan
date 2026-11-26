#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compiler/platform-private ABI. This is not the public Taipan Task API.
 *
 * Executor and task/frame storage belongs to the caller and must remain at a
 * stable address. Init is performed before publishing the storage. Reinit or
 * release requires completion AND removal/draining of all wake registrations.
 * Ignoring a wake after DONE does not make a dangling callback pointer safe.
 * The executor and hook context outlive all active API calls/workers, including
 * the tail of a poll_one call after task_done can first observe completion.
 *
 * With no lock hooks, every operation must run in one non-interrupting context.
 * Multicore/thread/interrupt users supply mutual exclusion with acquire/release
 * ordering. The token allows an IRQ provider to restore prior interrupt state.
 * Lock hooks must not call back into this executor. Poll and notify run unlocked.
 * Notify runs for every newly queued task (duplicate wakes are coalesced).
 * The provider chooses how many sleeping workers to wake for that notification.
 * A platform sleep implementation must close its own check/sleep notification
 * race; the core neither sleeps nor starts workers.
 */
struct taipan_task;
struct taipan_executor;

enum taipan_task_poll_result {
    TAIPAN_TASK_PENDING = 0,
    TAIPAN_TASK_COMPLETE = 1
};

typedef enum taipan_task_poll_result (*taipan_task_poll)(struct taipan_task *, void *);
typedef uintptr_t (*taipan_executor_lock)(void *);
typedef void (*taipan_executor_unlock)(void *, uintptr_t);
typedef void (*taipan_executor_notify)(void *);

enum taipan_task_state {
    TAIPAN_TASK_NEW,
    TAIPAN_TASK_QUEUED,
    TAIPAN_TASK_RUNNING,
    TAIPAN_TASK_WAITING,
    TAIPAN_TASK_DONE
};

struct taipan_executor {
    struct taipan_task *head;
    struct taipan_task *tail;
    taipan_executor_lock lock;
    taipan_executor_unlock unlock;
    taipan_executor_notify notify;
    void *context;
};

struct taipan_task {
    struct taipan_executor *executor;
    struct taipan_task *next;
    taipan_task_poll poll;
    void *frame;
    enum taipan_task_state state;
    unsigned wake_pending;
};

/* Init returns zero for invalid pointers/hooks and does not publish anything. */
int __taipan_executor_init(struct taipan_executor *, taipan_executor_lock,
    taipan_executor_unlock, taipan_executor_notify, void *context);
int __taipan_task_init(struct taipan_task *, struct taipan_executor *,
    taipan_task_poll, void *frame);

/* Submit starts a NEW task once. It does not run the callback synchronously. */
int __taipan_task_submit(struct taipan_task *);

/* Wake coalesces notifications. NEW/DONE tasks ignore notifications. */
int __taipan_task_wake(struct taipan_task *);

/* Run at most one ready callback. Zero means no ready work, not all tasks done.
 * A PENDING callback registers its wake source before returning; a wake arriving
 * during poll schedules another poll. COMPLETE publishes the finished result.
 */
int __taipan_executor_poll_one(struct taipan_executor *);
int __taipan_executor_ready(struct taipan_executor *);
int __taipan_task_done(struct taipan_task *);

#ifdef __cplusplus
}
#endif
