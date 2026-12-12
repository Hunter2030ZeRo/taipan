#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hosted synchronous-task ABI used by the compiler. Not a freestanding API.
 * Mode 0 uses the creating thread, 1 owns `workers` pool threads, and 2 starts
 * one platform thread per task. Non-pool modes require workers == 0.
 *
 * Callbacks/context remain valid until join. Start never copies their payload.
 * Join consumes a task exactly once and publishes all callback writes. A caller
 * must join its own tasks before leaving their context's scope. Destroy requires
 * all handles joined and no concurrent API callers; it stops/joins workers before
 * releasing executor storage. Sharing an executor does not transfer task ownership.
 * There is no detached work, cancellation, result box or reference counting.
 *
 * Creation and task bookkeeping allocate explicitly. Local submission/join must
 * occur on the creating thread; pool/thread submission is synchronized. A pool
 * worker helps its own ready queue while waiting for nested work, without adding
 * threads or allowing outside joiners to exceed the configured worker count.
 */
enum taipan_executor_mode {
    TAIPAN_EXECUTOR_LOCAL = 0,
    TAIPAN_EXECUTOR_POOL = 1,
    TAIPAN_EXECUTOR_THREAD = 2
};

void *__taipan_executor_create(uint32_t mode, int64_t workers, uint64_t source_offset);
void *__taipan_task_start(void *executor, void (*callback)(void *), void *context,
    uint64_t source_offset);
void __taipan_task_join(void *task);
void __taipan_executor_destroy(void *executor);

/* Cooperative suspension points in a hosted local Task. Outside a local
 * callback they use the calling thread. The caller retains the descriptor
 * until the operation completes. Byte I/O requires a nonblocking stream in
 * local mode and retries stale readiness. Read returns -1 at EOF. */
void __taipan_task_yield(uint64_t offset);
void __taipan_task_sleep_ms(int64_t delay, uint64_t offset);
void __taipan_task_wait_readable(int32_t fd, uint64_t offset);
void __taipan_task_wait_writable(int32_t fd, uint64_t offset);
int32_t __taipan_task_read_byte(int32_t fd, uint64_t offset);
void __taipan_task_write_byte(int32_t fd, uint32_t byte, uint64_t offset);

#ifdef __cplusplus
}
#endif
