# Scoped executors and tasks in `std.concurrent`

Import `Task` and `Executor` in each module that uses them. To migrate a
program that used the former global constructors, add the import below.
Qualified access such as `import std.concurrent as jobs` followed by
`jobs.Executor(...)` and `jobs.Task(...)` also works.

```python
from std.concurrent import Task, Executor

def calculate(value: i64) -> i64:
    return value * value

def main() -> None:
    pool: auto = Executor(mode="pool", workers=4)
    first: auto = Task(calculate, 10, executor=pool)
    second: auto = Task(calculate, 20, executor=pool)
    print(first.join())
    print(second.join())
```

Both calls submit work before the first wait. The program prints 100 then
400 even if the second task finishes first. Arguments are evaluated once
before submission. The task observes the original values even if the parent
later reassigns a binding.

## Explicit and automatic joins

`job.join()` waits synchronously for that task and returns the target's
scalar result. For a function returning `None`, use `job.join()` as a
statement. A join takes no arguments and consumes the handle. Two mutually
exclusive branches may each join the same task. A second join on any
possible path is a compile error, including through a loop backedge.

An unjoined task, including a standalone `Task(...)` call, still completes
before its scope exits. Its result is discarded. If only one branch joins,
the remaining branch waits at scope exit. This keeps early exits safe and
can hide a wait on a latency-sensitive return path. A task that never
finishes can prevent the parent from leaving its scope. Prefer an explicit
join to mark a synchronization point or to release a borrow early.

`taipanc` warns at the `Task(...)` call if any control-flow path can leave
its scope with that task still unjoined. A standalone submission also warns.
The warning appears once per source site on stderr, including with `--check`.
It does not prevent code generation or change the automatic wait. Explicitly
join on every exit path to silence it. An executor by itself never triggers
this warning.

## Execution modes

`mode` is required and must be a compile-time string:

| Mode | Behavior | Configuration |
| --- | --- | --- |
| `"local"` | Runs queued functions on the submitting thread while it waits for scoped completion | No `workers` argument |
| `"pool"` | Shares a fixed set of OS worker threads among submitted tasks | Explicit positive `workers: i64` |
| `"thread"` | Starts one dedicated OS thread per submitted task | No `workers` argument |

Worker count is neither the number of submitted tasks nor automatic subdivision
of a function. A constant invalid count is diagnosed by the frontend; a dynamic
invalid count or a failed OS allocation/thread operation terminates with a
runtime error. There is no implicit global pool, automatic worker growth or
fallback to another mode. `Task(..., mode=...)` is not supported in this stage;
pass `executor=` explicitly.

## Communicating between tasks

Use `join()` for one scalar result. Shared read-only inputs stay borrowed
until the relevant task joins. The [channel design](specification.md#channels)
covers multiple messages, bounded queues and shutdown. Channels are a proposal.

## Cooperative local I/O

The owner thread drives the ready queue while joining work. A local callback
can suspend inside an ordinary function. Its stack stays live until it returns.
Timers use a monotonic clock. The executor polls for readiness between runnable
tasks and sleeps in `poll` when all remaining work is waiting. See the
[example](../examples/local-io.tp) and [two-pipe test](../tests/native-executor.py).

Import `sleep` and `sleep_ms` from `std.time` and the other functions from `std.concurrent`.
A timer-only program can sleep without creating an executor or linking the local scheduler.

| Call | Behavior |
| --- | --- |
| `yield_now()` | Requeue the current job so another ready job can run. |
| `sleep(seconds)` | Wait for a finite nonnegative duration in seconds. Fractional seconds are allowed and zero yields. |
| `sleep_ms(delay)` | Wait for a nonnegative `i64` millisecond duration. Zero yields. |
| `wait_readable(fd)`, `wait_writable(fd)` | Wait for readiness, hangup or an error on an `i32` descriptor. |
| `read_byte(fd)` | Return an `i32` in 0–255 or −1 at end of stream. |
| `write_byte(fd, byte)` | Write a single `u8`. |

Keep each descriptor open and its flags unchanged through the last join.
Use nonblocking pipes or stream sockets with the byte helpers in local tasks.
The helpers require `O_NONBLOCK`, retry interrupted operations and suspend on
`EAGAIN`. Readiness alone cannot reserve bytes for the caller. Invalid descriptors
and unrecoverable stream errors terminate the process. Outside local tasks a
wait occupies the calling OS thread. Arbitrary blocking FFI, regular file I/O
and CPU loops without a yield can stall the entire local queue.

The hosted Linux adapter uses `ucontext` and a demand-paged 1 MiB virtual stack
with guard pages for each started local task. The mapping is released when the
callback finishes. Large stack frames and deep recursion must fit that limit.
The core ready queue and freestanding provider interface are unchanged.

## Lifetime and access

The compiler checks for outstanding tasks on block exit, return, break and continue.
It joins child tasks before releasing that scope's ordinary resources and
destroying any executors owned by the scope. Null-initialized creation slots
prevent cleanup of untaken branches and duplicate cleanup. Shared outer
executors remain alive after an inner scope finishes.

A loop body is a scope: tasks created in an iteration complete before the next
iteration reuses their storage. Submitting several tasks in the same scope lets
them run concurrently; putting a single task inside each iteration does not
create a group that outlives those iterations.

Task accepts direct, non-generic Taipan functions with a scalar or None return.
Arguments may be integers, floats, bool, char, Buffer, Vec, str, Mutex, RwLock or plain structs
composed recursively of these types. The frame stores scalar values and
descriptors for shared data. Buffer and Vec captures share the original allocation.

```python
from std.concurrent import Task, Executor

def read_first(data: Buffer) -> u32:
    return data.read(0)

def main() -> None:
    pool: auto = Executor(mode="pool", workers=2)
    data: auto = Buffer(1)
    data.write(0, 7)
    a: auto = Task(read_first, data, executor=pool)
    b: auto = Task(read_first, data, executor=pool)
    assert(a.join() == 7)
    # b may still be reading data here.
    assert(b.join() == 7)
    data.write(0, 8)
```

Each borrow lasts until its explicit or automatic join, even for local execution. Parent
and sibling reads can overlap for shared data. A vector with native
`@resource` leaves, its nested children and its slices require an exclusive
loan on every executor. Even a parent read must wait until join. The worker
receives read-only access. This does not guarantee that an external library
allows use on a different OS thread. See the [nested example](../tests/native-nested-loans.tp). A write through any alias of a field that a
child may read is rejected, including writes made through helper functions.
An unrelated field can still be written. Rebinding to a fresh Buffer permits
writes to the new storage while the frame retains the old storage.
`taipanc --explain-memory` shows managed arguments, Buffer paths and join sites.

For shared updates, pass a [Mutex or RwLock](specification.md#sync) and use
`with` in the worker. All tasks share the same lock. A guard must end before
a yield, sleep, new task, join or another acquisition. Waiting for the lock
can block the OS thread, including the thread running a local executor.
Passing a Box containing a native vector reserves the box and its
projected handles until join. For concurrent access pass the lock itself.
An RwLock protecting a vector that owns native handles serializes even
readers. A read guard still rejects mutation. Vectors holding only ordinary
borrowed views keep shared reads. Access to the backings remains checked
until join, independently of the lock.

A Task can add a borrowed row to a locked vector through a record field
or alias. The compiler records the possible new backing at submission.
Joining ends the Task's access, while a later read of the stored view
still requires its backing. A Task reading only `state.locks.right`
can overlap a new view stored through `state.locks.left` when the two
handles are distinct. If the handles may alias, join that Task first.
See the [lock alias example](../tests/native-lock-aliases.tp).

A lock can own a Buffer, Vec or Box. Move the resource into the lock before
submitting tasks and pass the same lock to each worker. See [sync.tp](../examples/sync.tp)
and [sync-managed.tp](../examples/sync-managed.tp).

Mutable parameter access, receivers, direct FFI targets, pointers, views other
than slices of vectors with native or borrowed rows, arrays, sum types, Task
and Executor handles and standalone `@resource` wrappers are excluded. A releaser
does not establish whether concurrent reads of an external handle are safe.
Functions may still use ordinary local resources and explicitly unsafe FFI
internally. The unsafe binding author remains responsible for foreign thread
safety.

Executor and Task handles use fresh `auto` local bindings. Task calls may also
be standalone statements. Handle aliasing, reassignment, passing/returning,
aggregate storage and taking their addresses are not supported. These limits
avoid claiming general inter-task ownership inference before it exists.

## Runtime boundary

The hosted adapter is a separate static archive member. Executor/task
bookkeeping allocates and uses pthreads; `@no_alloc` rejects its creation paths.
Argument frames use compiler-owned stack storage, kept alive until join.
Completion synchronization publishes callback results before the frame can be
reused. Executor shutdown waits for worker termination before freeing its state.

The private ready-queue core in `task.c` remains allocation-free and independent
of libc/OS support. Its freestanding tests do not make the hosted source-level
Executor API freestanding. Programs that never use Executor/Task do not select
the hosted adapter from the archive. External linking of emitted LLVM/object
files should include `-pthread`; taipanc's ELF path supplies its thread library.

Async def/await lowering, managed results, mutable captures, cancellation,
preemption and target-specific freestanding providers remain pending.
