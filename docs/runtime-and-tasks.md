# Minimal runtime, freestanding execution and tasks

This document records runtime constraints and the broader implementation path.
The [hosted Executor/Task subset](executors.md) is implemented for ordinary
functions. Async state-machine lowering and a freestanding driver mode remain
future work; no new compiler layer is introduced. The existing frontend → TIR → LLVM boundary and
`runtime/` / `std/` distinction remain intact. See
[specification.md §18](specification.md#18-runtime) for the adopted direction.

## Current implementation and limits

Stage 0 emits native code with small C runtime helpers. The current executable
link path in `compiler/src/driver/driver.cpp` supplies the host CRT, libc, compiler
support libraries, the Taipan static runtime archive and ICU arguments. ICU uses
`--as-needed`, but that alone does not prove every unused Unicode dependency is
absent: static archives select object files, which can contain several helpers.
The builtin expansion isolates Unicode strip/case helpers in
`runtime/src/strings_unicode.c`, so basic string operations do not select that
object just to reach another string helper. This is a source/link boundary;
actual dependency and size claims still require link inspection and measurement.
`runtime/CMakeLists.txt` continues to declare ICU as a hosted runtime dependency.

Checked builtin failure paths still use hosted support where implemented (for
example, a runtime error for an empty numeric `min`/`max` reduction). Splitting
Unicode support does not make these error paths libc-free.

Object/LLVM output is available separately from executable linking. Producing an
object file does not establish a supported freestanding target: startup, target
ABI, helper dependencies, failure handling and a complete link still need proof.
The private ready-queue executor is implemented with caller-owned storage and
platform synchronization/notification hooks; see [task-executor.md](task-executor.md).
Async state-machine lowering, suspension frames and a freestanding executable
mode are not yet implemented. The hosted subset implements lexical Task cleanup and callback frames for
scalars and read-only Buffer, str and plain struct arguments. Compiler/Hiss build parallelism is
separate from concurrency in generated Taipan programs.

The existing resource implementation emits scope cleanup with active carrier
flags and retained-alias comparisons. It uses neither GC nor reference counting,
but it does have generated bookkeeping. Suspended-frame cleanup, cancellation,
foreign unwinding and general partially initialized resources are outside its
current guarantees. See [memory-management.md](memory-management.md).

## Required cost and dependency rules

- Sequential code must not acquire a scheduler, worker pool, background thread,
  periodic management task or mandatory heap merely because the language also
  supports concurrency.
- Optional support must itself be small. Track linked code/data, stack and task
  storage, allocations, startup and scheduling cost; optional linkage alone is
  not a performance result.
- Use compile-time lifetime/access analysis first. Do not recover an unproved
  safe program through GC, hidden RC, payload cloning or implicit copy-on-write.
- A no-heap configuration must have a provable or explicitly bounded storage
  plan. Capacity exhaustion must have a defined diagnostic or failure path;
  silently selecting the hosted allocator is not permitted.
- Capabilities come from the target/platform and selected libraries. Unsupported
  operations must identify the missing capability instead of silently linking a
  hosted implementation.
- Language builtins and the user-facing standard library are distinct. A name
  available without an import does not imply a dependency on libc or an OS, nor
  does it guarantee that every overload can operate without support code.

The following is a dependency classification for implementation and auditing,
not a new public module layout or a claim that all rows are implemented:

| Operation | Minimum potential dependency | Freestanding requirement |
| --- | --- | --- |
| Scalar arithmetic/comparison, fixed-size metadata and numeric reductions | Generated native code and any target compiler helpers | No OS/allocator; audit target-specific helper calls |
| Checked arithmetic/indexing/invalid conversion | Check plus failure path | Target trap or explicit platform failure implementation; no implicit stderr/abort dependency |
| UTF-8 traversal or scalar validation | Small encoding helpers | No intrinsic need for an OS, heap or full Unicode database |
| Constructing variable-length strings/Buffer | Storage and cleanup | Explicitly supported allocation/storage provider |
| Full Unicode case conversion | Unicode tables/implementation | Optional provider; do not attach ICU to unrelated scalar operations |
| Printing/input/files/sockets | I/O destination or device/backend | Platform integration; absent facilities are unavailable |
| Async suspension and runnable tasks | Frames, ready state and wakeup | Selected executor/storage/platform support only |
| Parallel task execution | Execution contexts and synchronization | OS/RTOS threads or a multicore platform provider |

Python-compatible builtin call spelling should not imply CPython's dynamic
object model or its runtime. Each supported overload must document its accepted
static types, return type, failure behavior and support requirements. Libraries
with dynamic storage, I/O or reflection need separate decisions; they should not
be smuggled into the minimal runtime through a broad builtin registry.

## One task interface, replaceable execution support

A task is a unit of independently scheduled work. Async describes suspension and
resumption. Parallelism requires more than one execution context; neither a task
handle nor an async call guarantees it. The selected common user interface
covers starting work, waiting for results and scoped completion, while execution
policy selects an appropriate provider.

Import the constructors at module scope. The following function submits
both tasks before waiting for their results.

```python
from std.concurrent import Executor, Task

def calculate(value: i64) -> i64:
    return value * value

def main() -> None:
    pool: auto = Executor(mode="pool", workers=4)
    first: auto = Task(calculate, 10, executor=pool)
    second: auto = Task(calculate, 20, executor=pool)
    print(first.join())
    print(second.join())
```

Both tasks share one executor; submission does not create a pool per task.
Execution policy and worker count belong to that executor. Worker count is
execution capacity, not task count or automatic decomposition of a function.
The example is supported by the hosted Stage 0 subset. Executor and the local,
pool and thread mode names are implemented; default policy, inheritance and
advanced configuration remain future work.
Task passes the function and arguments separately instead of passing the result
of `calculate(10)`. The earlier `Task(..., mode="pool")`
shorthand is not implemented; this stage requires an explicit executor object
and creates no hidden global pool.
`async def` and `await` remain the selected suspension/resumption spelling;
`Task(...)` replaces the earlier `spawn` proposal. Task/Executor calls are implemented;
async def and await remain selected but unimplemented source syntax.

Execution placement and suspension representation are independent. Implemented hosted
placement names are `local` (current-thread executor), `pool` (worker executor)
and `thread` (dedicated platform thread). The default/inherited policy
and additional provider selection remain open. Stackless async tasks can run on either
one or multiple workers; a `fiber` mode would additionally require a stackful
implementation and must not be advertised as already available.

Every started child must complete before its creating scope exits, even if its
handle is unused. This applies to fallthrough, return and loop exits from that
scope. The compiler must retain parent storage until children and outstanding
wake callbacks no longer access it, then perform RAII cleanup. This is the
adopted language rule. A synchronous `job.join()` ends that task's
borrow early. Scope cleanup waits only for outstanding tasks. This applies
to scalar arguments and scoped read-only sharing of Buffer, str and plain structs.

Sharing an executor does not move a child's lifetime into the executor's scope.
Each child still belongs to its creating scope. The executor must outlive every
task, callback and API call using it. Exiting a child scope does not shut down
an executor owned by an outer scope. The owner's RAII shutdown must establish work
completion, drain wake registrations and worker access, then release executor
resources. This lifetime relationship must be proved without GC or hidden RC.

| Environment | Concurrency mechanism | Parallel execution |
| --- | --- | --- |
| Hosted process | Optional event loop and/or worker executor | OS threads when explicitly selected |
| RTOS | Executor hosted by RTOS tasks, notifications and timers | RTOS support and available cores |
| Custom kernel | Kernel-provided scheduler, wait/wake and interrupts | Kernel-created execution contexts |
| Single-core bare metal | Cooperative ready queue and interrupt-driven wakeups | None; tasks progress by taking turns |
| Multicore bare metal | Platform starts cores and owns executor queues | Multiple cores with correct shared-memory synchronization |

Task support must not hide the lower platform layer from system programmers.
Thread/context creation, join, wait/wake and atomics can be exposed independently
through libraries and target integration. Raw context switches, interrupt
configuration and direct FFI remain unsafe boundaries. Normal safe application
code uses the inferred lifetime/access model on top of those verified contracts.

A plain CPU-bound function can occupy a selected worker until it returns. On a
single cooperative executor, it prevents other work from progressing until it
yields through a supported suspension point. Task creation must not imply that
the compiler inserts preemption or transforms arbitrary blocking FFI into
nonblocking I/O. A blocking-work policy may use explicitly configured threads;
a platform with no such capability must diagnose or reject that policy.

## Proposed first async representation

Start by evaluating stackless async lowering: store only state that survives a
suspension in a compiler-generated frame, with a resume state and explicit
completion/cleanup paths. Keep the transformation in TIR passes; it does not
require an additional user-visible IR or a managed runtime. This is a proposal,
not a decision that rules out later stackful support.

The prototype should establish these contracts before exposing a stable API:

1. Calling an async function creates or prepares its computation according to a
   specified rule; it does not implicitly create an OS thread. Whether execution
   starts immediately or only on first resume remains a language decision.
2. Awaiting unfinished work records the continuation and returns control to its
   executor. Wakeup makes the operation eligible to resume. Readiness checks and
   registration must close the race where completion occurs between them.
3. Only one executor may run a particular frame at once. Duplicate wakeups are
   coalesced or otherwise handled without concurrent resumption or lost work.
4. Live aliases, managed values, initialized-field state and cleanup obligations
   survive suspension. Addresses into a frame constrain its movement; no raw
   relocation while an outstanding reference points inside it.
5. Cancellation requests do not immediately destroy the frame. Before frame
   cleanup or reuse, establish completion and ensure no running resume,
   registered callback, interrupt/DMA operation or child task can still access
   its storage. A completion query alone does not drain those users.
6. Scoped frames may use caller/group storage; fixed task instances may use
   static storage. A general dynamically growing task graph needs another
   explicit storage strategy. Async alone is not proof of allocation freedom.

Python distinguishes coroutine calls from scheduling independent Tasks. Taipan
can retain that familiar distinction without adopting Python's object lifetime
or executor implementation. [Python coroutine and task documentation](https://docs.python.org/3/library/asyncio-task.html)

Embassy demonstrates an embedded executor using statically allocated task
storage and a replaceable platform sleep/wake boundary. This supports the
feasibility of a no-heap implementation for appropriate workloads, not a claim
that every Taipan task graph can fit static storage. [Embassy executor documentation](https://docs.embassy.dev/embassy-executor/git/std/index.html)

## Required executor/platform contracts

The following are semantic responsibilities, not chosen function names or a
public ABI:

- **Storage:** obtain a frame/task slot with known size, alignment, lifetime,
  placement and exhaustion behavior; return it only after all users are gone.
- **Scheduling:** publish ready work, run it once at a time and publish result
  completion with the memory ordering required by waiting contexts.
- **Wakeup:** notify from allowed thread/interrupt contexts without losing a
  notification around executor sleep. Define registration removal and in-flight
  callback draining before frame reuse; raw frame pointers cannot outlive it.
- **Progress:** distinguish cooperative suspension from blocking calls. Specify
  affinity, migration, fairness and whether a stalled worker can prevent join.
- **Platform services:** supply threads/cores, sleep/wake, timers, I/O completion
  and appropriate synchronization only when selected features need them.
- **Failure:** report unavailable capabilities, storage exhaustion and startup
  failure. No hidden migration to a heavier execution mode.

Parent/task-group ownership of storage and result slots is the first candidate
for implementing the adopted scope-completion rule without a global registry
or hidden reference counts. It still requires proof that all scheduled work and
outstanding wake registrations are drained. An async parent must be able to
suspend while waiting for children; blocking every worker in a bounded pool
would prevent the children from progressing. Dropping a handle does not detach
the task or waive scope completion. Detached tasks are not part of the adopted
rule and have no approved public API.

## Memory safety, synchronization and cleanup

Apply the existing logical-value/binding principle across task boundaries.
Unchanged values may have multiple read references. Mutation, capture lifetime,
frame movement and cross-thread sharing require analysis of actual overlapping
access, including values observed after resumption. A single-thread executor
still needs this analysis because other tasks run during suspension.

A Mutex is a synchronization primitive; a lock guard carries the scoped right to
access protected data and an unlock obligation. The guard's protected references
must not escape its valid lock interval. Do not insert locks around arbitrary
reads/writes and assume that this establishes a correct compound transaction.
The first design should reject holding a blocking lock across suspension unless
an explicit contract proves both safety and progress; an async-aware lock needs
its own wait/cancel/unlock rules.

Interrupt handlers cannot wait for a lock held by interrupted code. Disabling
interrupts on one core does not exclude accesses from another core; multicore
providers need suitable atomic operations or cross-core exclusion. Which
operations are interrupt-safe must be part of the platform contract.
[Embedded Rust concurrency documentation](https://docs.rust-embedded.org/book/concurrency/)

Cancellation of an I/O request does not necessarily mean a device has stopped
using a buffer. Parent exit must wait for actual cessation of access, or follow a
separately proved ownership transfer. Do not destroy live buffers, release locks
from the wrong execution context or abandon cleanup obligations merely because
a cancellation flag was set. The current synchronous RAII tests do not establish
these properties.

## Implementation and proof sequence

1. **Runtime/builtin baseline:** record undefined symbols and actual link
   dependencies for empty, scalar-only, checked-arithmetic, UTF-8, allocating,
   Unicode and I/O examples. Measure stripped code/data and deployment libraries
   separately. Preserve native ELF behavior while making dependency boundaries
   explicit; no directory reorganization is required for this audit.
2. **Freestanding link contract:** establish target startup, failure hooks and
   allowed compiler support routines. Link a scalar/checked example without host
   CRT/libc/ICU and inspect its symbols. A host object audit alone is insufficient;
   execute on the selected target or emulator and label that evidence correctly.
3. **Async/TIR prototype:** after syntax and call semantics are approved, test
   suspension, nested await, frame address stability and cleanup on every defined
   normal/cancel path. Prove lifetime rejection for escaping captures.
4. **Single-context executor:** fixed storage first; exercise wake-before-wait,
   wake-during-registration, duplicate wakeup, idle sleep, capacity exhaustion
   and cancellation with in-flight callbacks. Audit all allocations and stacks.
5. **Parallel provider:** add OS threads first where useful, then selected
   RTOS/bare-metal integration. Stress publication ordering, shutdown/join,
   migration/affinity and simultaneous wakeups. Host race tests do not substitute
   for target interrupt/multicore validation.

Record compiler/options/target with each measurement and report change from the
baseline. Track empty-program cost, peak/idle memory, allocations per task,
frame/stack size, wake-to-run latency and worker count. Do not pick numerical
budgets without measurements or describe proposed checks as passing tests.

Selected surface spelling: `async def`, `await` and
`Task(function, arguments..., executor=...)`, using a shared executor object
configured with execution policy and worker count. Children must complete before their
creating scope exits. Still undecided: direct async call start behavior;
supported callables and argument forwarding details; public handle/result types;
await contexts and repeated wait; advanced executor configuration, mode
defaults, optional shorthand and policy propagation;
cancellation/error delivery and cleanup details; detached work;
stackful support; preemption/migration; the atomic memory model; and the extent
of progress/deadlock diagnostics. Those decisions need review before
implementation changes observable language behavior.
