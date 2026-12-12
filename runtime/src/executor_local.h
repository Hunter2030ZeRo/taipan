/* Private to executor.c. All access to local queues, parked frames and
 * context switches stays on the executor's owner thread. The platform-
 * independent ready queue in task.c remains the sole runnable queue. */
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef __has_feature
#define __has_feature(name) 0
#endif
#if __has_feature(address_sanitizer) || defined(__SANITIZE_ADDRESS__)
#define TAIPAN_ASAN 1
#include <sanitizer/common_interface_defs.h>
#endif
#if __has_feature(thread_sanitizer) || defined(__SANITIZE_THREAD__)
#define TAIPAN_TSAN 1
#include <sanitizer/tsan_interface.h>
#endif

struct local_frame {
    ucontext_t caller, job;
    void *mapping;
    size_t bytes;
    int complete;
    struct hosted_task *task;
    struct local_frame *next;
    int descriptor;
    short events;
    uint64_t deadline_ns;
    uint64_t offset;
#ifdef TAIPAN_ASAN
    void *job_fake, *caller_fake;
    const void *caller_bottom;
    size_t caller_size;
#endif
#ifdef TAIPAN_TSAN
    void *caller_fiber, *job_fiber;
#endif
};

static struct local_frame *active_frame(void) {
    return current_task ? current_task->local : NULL;
}

static void entered_local(struct local_frame *frame) {
    (void)frame;
#ifdef TAIPAN_ASAN
    __sanitizer_finish_switch_fiber(frame->job_fake, &frame->caller_bottom, &frame->caller_size);
#endif
}

static void leave_local(struct local_frame *frame) {
#ifdef TAIPAN_ASAN
    __sanitizer_start_switch_fiber(frame->complete ? NULL : &frame->job_fake, frame->caller_bottom, frame->caller_size);
#endif
#ifdef TAIPAN_TSAN
    __tsan_switch_to_fiber(frame->caller_fiber, 0);
#endif
    if (swapcontext(&frame->job, &frame->caller))
        executor_error("local Task suspension failed", frame->offset);
    entered_local(frame);
}

static void local_entry(void) {
    struct local_frame *frame = active_frame();
    entered_local(frame);
    current_task->callback(current_task->context);
    frame->complete = 1;
    leave_local(frame);
    executor_error("completed local Task resumed", frame->offset);
}

static struct local_frame *make_local_frame(struct hosted_task *task) {
    const uint64_t offset = task->executor->source_offset;
    struct local_frame *frame = calloc(1, sizeof(*frame));
    if (!frame || getcontext(&frame->job)) executor_error("local Task context failed", offset);
    frame->task = task;
    frame->offset = offset;
    /* Linux demand-pages the stack. Guard both ends and release it immediately
     * upon completion even when the handle is joined much later. */
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) executor_error("local Task page size unavailable", offset);
    const size_t stack_size = 1024 * 1024;
    frame->bytes = stack_size + 2 * (size_t)page;
    frame->mapping = mmap(NULL, frame->bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (frame->mapping == MAP_FAILED) executor_error("local Task stack allocation failed", offset);
    void *stack = (char *)frame->mapping + page;
    if (mprotect(stack, stack_size, PROT_READ | PROT_WRITE))
        executor_error("local Task stack protection failed", offset);
    frame->job.uc_stack = (stack_t){.ss_sp = stack, .ss_size = stack_size};
    frame->job.uc_link = NULL;
    makecontext(&frame->job, local_entry, 0);
#ifdef TAIPAN_TSAN
    frame->job_fiber = __tsan_create_fiber(0);
#endif
    return frame;
}

static enum taipan_task_poll_result resume_local(struct hosted_task *task) {
    if (!task->local) task->local = make_local_frame(task);
    struct local_frame *frame = task->local;
    struct hosted_executor *previous_executor = current_executor;
    struct hosted_task *previous_task = current_task;
    current_executor = task->executor;
    current_task = task;
#ifdef TAIPAN_ASAN
    __sanitizer_start_switch_fiber(&frame->caller_fake, frame->job.uc_stack.ss_sp, frame->job.uc_stack.ss_size);
#endif
#ifdef TAIPAN_TSAN
    frame->caller_fiber = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(frame->job_fiber, 0);
#endif
    if (swapcontext(&frame->caller, &frame->job))
        executor_error("local Task resumption failed", frame->offset);
#ifdef TAIPAN_ASAN
    __sanitizer_finish_switch_fiber(frame->caller_fake, NULL, NULL);
#endif
    current_task = previous_task;
    current_executor = previous_executor;
    if (!frame->complete) return TAIPAN_TASK_PENDING;
#ifdef TAIPAN_TSAN
    __tsan_destroy_fiber(frame->job_fiber);
#endif
    if (munmap(frame->mapping, frame->bytes))
        executor_error("local Task stack release failed", frame->offset);
    free(frame);
    task->local = NULL;
    return TAIPAN_TASK_COMPLETE;
}

/* A callback can join a child on another local executor. The outer waiters
 * and ready tasks must continue to make progress while the inner join runs. */
struct local_loop {
    struct hosted_executor *executor;
    struct local_loop *outer;
};
static _Thread_local struct local_loop *loops;

static uint64_t monotonic_ns(uint64_t offset) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) executor_error("Executor clock query failed", offset);
    return (uint64_t)now.tv_sec * 1000000000 + (uint64_t)now.tv_nsec;
}

static void park_local(int fd, short events, uint64_t deadline_ns, uint64_t offset) {
    struct local_frame *frame = active_frame();
    frame->descriptor = fd;
    frame->events = events;
    frame->deadline_ns = deadline_ns;
    frame->offset = offset;
    frame->next = current_executor->waiting;
    current_executor->waiting = frame;
    leave_local(frame);
}

static struct hosted_executor *runnable_local(void) {
    for (struct local_loop *loop = loops; loop; loop = loop->outer)
        if (loop->executor->ready.head) return loop->executor;
    return NULL;
}

static int drive_local(int may_sleep) {
    size_t count = 0;
    uint64_t deadline = UINT64_MAX;
    for (struct local_loop *loop = loops; loop; loop = loop->outer) {
        for (struct local_frame *f = loop->executor->waiting; f; f = f->next) {
            if (f->descriptor >= 0) ++count;
            else if (f->deadline_ns < deadline) deadline = f->deadline_ns;
        }
    }
    struct hosted_executor *ready = runnable_local();
    if (!count && deadline == UINT64_MAX) return ready ? poll_one(ready) : 0;

    /* A zero timeout while ready work exists prevents a yielding callback
     * from starving timers and descriptors. With no ready work, poll sleeps. */
    const uint64_t offset = loops->executor->source_offset;
    struct pollfd small[16];
    struct pollfd *fds = count <= 16 ? small : calloc(count, sizeof(*fds));
    if (!fds) executor_error("Executor poll allocation failed", offset);
    size_t index = 0;
    for (struct local_loop *loop = loops; loop; loop = loop->outer)
        for (struct local_frame *f = loop->executor->waiting; f; f = f->next)
            if (f->descriptor >= 0) fds[index++] = (struct pollfd){f->descriptor, f->events, 0};
    int timeout = 0;
    if (!ready && may_sleep) {
        timeout = -1;
        if (deadline != UINT64_MAX) {
            const uint64_t now = monotonic_ns(offset);
            const uint64_t ms = now >= deadline ? 0 : 1 + (deadline - now - 1) / 1000000;
            timeout = ms > INT_MAX ? INT_MAX : (int)ms;
        }
    }
    const int result = poll(fds, count, timeout);
    if (result < 0 && errno != EINTR) executor_error("Executor poll failed", offset);
    const uint64_t now = deadline == UINT64_MAX ? 0 : monotonic_ns(offset);
    index = 0;
    for (struct local_loop *loop = loops; loop; loop = loop->outer) {
        struct local_frame **link = &loop->executor->waiting;
        while (*link) {
            struct local_frame *f = *link;
            int wake = now >= f->deadline_ns;
            if (f->descriptor >= 0) {
                const int events = result > 0 ? fds[index].revents : 0;
                ++index;
                if (events & POLLNVAL) executor_error("invalid file descriptor", f->offset);
                wake = events & (f->events | POLLERR | POLLHUP);
            }
            if (wake) {
                *link = f->next;
                f->next = NULL;
                (void)__taipan_task_wake(&f->task->ready);
            } else link = &f->next;
        }
    }
    if (fds != small) free(fds);
    ready = runnable_local();
    return ready ? poll_one(ready) : 0;
}

static void join_local(struct hosted_task *task) {
    struct local_loop loop = {task->executor, loops};
    struct local_loop *found = loops;
    while (found && found->executor != task->executor) found = found->outer;
    if (!found) loops = &loop;
    while (!__taipan_task_done(&task->ready)) (void)drive_local(1);
    if (!found) loops = loop.outer;
}
