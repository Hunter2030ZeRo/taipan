# Scoped executors and tasks

Stage 0 supports explicitly created executors and tasks targeting ordinary
Taipan functions. The frontend remains LLVM-independent; compiler lowering uses
the existing TIR, memory plan and LLVM backend. This is not async-function
state-machine lowering.

```python
def calculate(value: i64) -> None:
    print(value * value)

def main() -> None:
    pool: auto = Executor(mode="pool", workers=4)
    first: auto = Task(calculate, 10, executor=pool)
    Task(calculate, 20, executor=pool)
```

The two calls submit independent work to one shared executor. A discarded Task
handle still belongs to the creating scope. Submission does not wait for the
callback to complete. Arguments are evaluated once before submission; the task
observes those scalar values even if the parent later reassigns its binding.
This does not introduce payload cloning or shared mutable captures.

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

## Lifetime and access

The compiler inserts joins on normal block exit, return, break and continue.
It joins child tasks before releasing that scope's ordinary resources and
destroying any executors owned by the scope. Null-initialized creation slots
prevent cleanup of untaken branches and duplicate cleanup. Shared outer
executors remain alive after an inner scope finishes.

A loop body is a scope: tasks created in an iteration complete before the next
iteration reuses their storage. Submitting several tasks in the same scope lets
them run concurrently; putting a single task inside each iteration does not
create a group that outlives those iterations.

The initial safe boundary accepts direct, non-generic Taipan functions with
integer, floating-point, bool or char parameters and a scalar or None return.
Mutable parameter access, receivers, direct FFI targets and managed values,
pointers, views or aggregates crossing the task boundary are diagnosed.
Functions may still use ordinary local resources and explicitly unsafe FFI
internally. The unsafe binding author remains responsible for foreign thread
safety. Scalar return values are discarded; result retrieval and await are not
implemented yet.

Executor and Task handles use fresh `auto` local bindings. Task calls may also
be standalone statements. Handle aliasing, reassignment, passing/returning,
aggregate storage and taking their addresses are not supported. These limits
avoid claiming general inter-task ownership inference before it exists.

## Runtime boundary

The hosted adapter is a separate static archive member. Executor/task
bookkeeping allocates and uses pthreads; `@no_alloc` rejects its creation paths.
Scalar argument frames use compiler-owned stack storage, kept alive until join.
Completion synchronization publishes callback results before the frame can be
reused. Executor shutdown waits for worker termination before freeing its state.

The private ready-queue core in `task.c` remains allocation-free and independent
of libc/OS support. Its freestanding tests do not make the hosted source-level
Executor API freestanding. Programs that never use Executor/Task do not select
the hosted adapter from the archive. External linking of emitted LLVM/object
files should include `-pthread`; taipanc's ELF path supplies its thread library.

Still pending: async def/await lowering, result access, managed captures, public
cancellation/detach, stackful fibers and target-specific freestanding providers.
