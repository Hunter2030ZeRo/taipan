# Task executor core

This document describes the compiler/platform-private ready-queue core. The
[hosted Executor/Task API](executors.md) now connects ordinary functions to
local, pool and dedicated-thread execution with compiler-generated scoped joins.
Async state-machine lowering is still pending. Programs do not acquire a
scheduler or workers merely by linking the Taipan runtime archive.

## Implemented execution boundary

`runtime/include/taipan/task.h` and `runtime/src/task.c` implement an intrusive
ready queue. The application/compiler owns the executor, task nodes and frame
storage; the core never allocates, moves or frees them. There is no global
executor, thread creation, polling thread, GC, reference count, libc or ICU call.
The object is selected from the runtime archive only when referenced.

The private ABI has initialization, submission, wake, one-step polling and
completion/readiness queries. Submission queues a new task without executing it
inside the submit call. A callback performs one resume step and returns pending
or complete. Pending work becomes runnable after a wake; a wake arriving during
the callback causes another poll after the current callback has returned.
Duplicate notifications do not link the same task twice. A node is polled by at
most one worker at a time.

The core uses these states:

```text
NEW --submit--> QUEUED --poll--> RUNNING --complete--> DONE
                   ^               |
                   |               +--pending + wake--> QUEUED
                   +--wake-- WAITING <--pending without wake
```

Notification occurs outside the lock for every newly queued task, so a provider
can wake additional sleeping workers. Poll callbacks also execute outside the
lock. Callback result data becomes observable through a completion query using
the same synchronization provider. An empty ready queue does not mean every task
is complete: some may be waiting for an event.

## Single context, interrupts and parallel workers

With no synchronization hooks, all calls must occur in one non-interrupting
execution context. That mode is appropriate for a cooperative main loop. An
interrupt must not call the unsynchronized executor concurrently.

Threaded, multicore or interrupt-driven providers supply lock/unlock hooks with
mutual exclusion and acquire/release ordering. The lock returns an opaque token
so an interrupt provider can restore the previous interrupt state. Local interrupt
masking alone is not mutual exclusion between cores. Invalid one-sided
lock/unlock hook pairs are rejected during initialization.

The optional notify hook is a platform notification; it does not start a thread.
An OS/RTOS provider may use it to wake workers. A bare-metal provider may arrange
an interrupt/event or keep driving the queue in its main loop. The provider must
close its own readiness-check/sleep race and define which hook calls are safe in
an interrupt. It must not wait for a lock owned by the interrupted context.

Multiple platform-owned workers may call the same executor. The core provides
queue and per-node serialization through the hooks; worker creation, shutdown,
CPU affinity and fairness beyond FIFO queue order belong to the provider.

## Storage and completion contract

Initialize nodes before publishing them. A submitted node cannot be submitted
again, and a running/queued node must not be reinitialized. A complete task
ignores later wake calls only while its storage remains valid; this is not
protection against callbacks that point to freed memory.

Before reusing or releasing a frame/node, its owner must establish completion,
unregister wake sources and drain in-flight callbacks/API calls. Executor and
provider context storage must also outlive all active workers and hook calls.
The API deliberately does not equate a cancellation request with termination.
Cancellation, detached tasks and safe language-level capture lifetimes are not
provided by this core alone.

## Compiler integration still required

The existing synchronous LLVM emitter keeps SSA values, variable merge nodes,
array backing and RAII carrier slots within one invocation. An async function
cannot safely return pending and reuse those local addresses on a later call.

The proposed async implementation extends existing TIR task creation with
await operations and a suspension-frame plan. Resume dispatch must reload live
values, places and cleanup state from stable frame storage. Suspension must not
run scope cleanup. Child completion must precede releasing parent storage that
the child can still access.

A fixed-frame implementation can initially reject recursive task-frame layouts,
escaping task handles and unsupported managed captures instead of silently
allocating or copying payloads. Managed locals require their RAII slots to move
into the frame; captured Buffer/str/native resources and views additionally need
inter-task retention/access analysis. Ordinary call analysis is insufficient.

The chosen flow creates an executor and passes it through
`Task(calculate, 10, executor=pool)`: the function and its
arguments are supplied separately; `calculate(10)` is not called first to obtain
an argument for Task. Execution policy and worker count are configured on the
shared executor, not separately on every task. An illustrative constructor is
`Executor(mode="pool", workers=4)`; the three initial mode names are implemented
with explicit selection. Defaults, policy inheritance and advanced configuration
remain future work. Execution placement (local context, worker pool, dedicated platform
thread) is distinct from suspension representation (stackless async or stackful
fiber). This core implements neither worker ownership nor stackful switching.

The hosted adapter in `executor.c` supplies the `std.concurrent` executor's
configuration, worker management and shutdown. An explicit `job.join()`
waits for completion before reading the result from the caller-owned frame.
TIR cleanup metadata joins outstanding tasks
before releasing parent resources and closes executors owned by the scope.
Sharing an executor does not extend a child's creating scope. Hosted tasks
support scalars and scoped read sharing of Buffer, str and nested plain structs.
Async suspension remains pending. See [executors.md](executors.md)
for accepted syntax, limits and allocation costs.

Whether a direct async call prepares a lazy computation remains undecided, as
do await contexts, handle/result types and error/cancellation delivery. Detach
is not part of the adopted scope rule. The internal executor is usable for
testing the missing mechanisms without pretending they are already provided.

## Validation

`tests/task-runtime.c` covers alternating state machines, queue order, duplicate
submission/wake, completion publication, external wake during an active poll and
concurrent workers. It checks that the same frame never has two active callbacks.
`tests/task-runtime.py` builds and executes the fixture at O0/O2 and with
ASan/UBSan, then builds the core with freestanding flags, inspects undefined
symbols and runs a static host ELF without libc/startup libraries.

These are actual host-thread and host-ELF tests. They do not establish MCU/RTOS
interrupt behavior, a completed platform sleep adapter, compiler-generated async
frames, or safe Task use from Taipan source. See
[runtime-and-tasks.md](runtime-and-tasks.md) for the wider architecture.
