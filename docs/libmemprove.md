# libmemprove — memory inference and proof

Taipan's compiler has three independently built stages. TIR remains its only
middle representation:

```text
taipan_frontend -> taipan_tir -> libmemprove -> taipan_backend -> LLVM IR
                                  |                            -> native code
                                  +-- analysis / MemoryPlan / certificate check
taipanc (taipan_core driver) orchestrates the pipeline and links executables.
```

The C++23 target `memprove` (alias `taipan::memprove`, artifact
`libmemprove.a`) owns the existing inference and placement code. Its interface
is `analyze_memory(Tir)`, `plan_memory(Tir, Analysis)`,
`verify_initialization`, `verify_value_definitions`, `verify_resource_carriers`,
`verify_execution_lifetimes`, `verify_array_identities`,
`verify_managed_identities`, `verify_buffer_bounds` and `verify_buffer_lifetimes` in `analysis/memory.hpp`.
The TIR
library is shared with frontends and backends; it does not introduce another IR.
The middle-end depends on frontend type/diagnostic definitions, TIR and the
host threading library; it does not depend on LLVM, LLD or generated-program
runtime libraries. The backend and driver are separate CMake targets.

## Binding initialization and TIR value definitions

Lean 4.19.0 defines a pure functional certificate checker in
`libmemprove/proof/Initialization.lean`. Each TIR binding is modeled by a
Boolean definite-initialization fact. The certificate is the existing
`MemoryPlan.initialized_in` table. The independent C++23 checker projects
the actual instructions into per-binding ordered events and folds over them:

- A direct `TirRead` or `TirAddress` requires an initialized binding.
- A `TirAssign` establishes initialization.
- Other instructions do not modify this abstract fact.

For every CFG block, the native checker computes the exit fact by applying a
finite transition table. On every edge, including loop backedges, it checks
that the exit fact implies the target's entry fact. At the function entry only parameters may
be claimed initialized. The adapter rejects inconsistent table dimensions and
invalid block/place/value IDs. The theorem `checkBytes_sound` establishes that
an accepted encoded trace cannot read before initialization, and `path_sound`
composes those checked summaries along arbitrary finite CFG paths. The result
allows conservative entry facts and covers any finite number of loop iterations.
The checker is called both before returning the memory plan and at LLVM lowering
for independently supplied plans.

The Lean theorem `runSteps_equiv` proves that scanning the ordered operations
using the finite transition function is equivalent to the original recursive
model for arbitrary trace lengths. Lean serializes that transition function and
the implication truth table into `src/analysis/initialization_rules.hpp`. Proof
builds regenerate the header and require an exact match before compiling the
native checker. C++ evaluates those immutable tables directly: no Lean objects,
language bridge or Lean runtime is required.

This proves the abstract **TIR binding initialization** rules, not the
initialization of every byte in an object.

The same read/define rules now check every TIR `ValueId`, including scalars
and aggregate values. `MemoryPlan.defined_in` is the per-block must-definition
certificate produced by the existing analysis. At entry no temporary is
defined. Each operand, assignment, store and terminator must refer to an
already-defined value; each static definition must occur at most once.
The checker verifies facts on every CFG edge. Repeated execution of a
definition in a loop remains legal. The abstract path theorem establishes
definition-before-use, not the full type correctness of TIR.

## Resource carrier availability

Every resource-typed place or TIR value has a logical carrier in the existing
backend (including Buffer, str and managed aggregate types). The model now
adds a `drop` transition to the same proved availability automaton:

| Operation | Unavailable | Available |
| --- | --- | --- |
| Read/use | reject | available |
| Define/rebind | available | available |
| Drop carrier | unavailable | unavailable |

Dropping one carrier does **not** drop the storage of its surviving aliases.
Cleanup of an inactive carrier is also allowed, corresponding to the existing
active-slot guard. `drop_requires_redefinition`, `drop_idempotent` and the
extended arbitrary-path theorem establish the abstract rules.

`MemoryPlan.resource_live_in` contains definite availability facts in
resource-place order followed by resource-value order, per CFG block. Only
parameters have an available carrier at entry. The C++ planner computes
the greatest must-dataflow fixed point with intersection at joins, then the
independent checker validates the ordered events and every CFG edge. Resource
operands must be available before the operation; assignment/definition makes
the destination available. RAII cleanup invalidates just the listed carriers.
At a return, return and updated-receiver operands are read before end-of-block
cleanup, matching the backend's retained-return handling. The verifier also
requires that the plan's cleanup schedule agrees exactly with the source TIR
and that cleanup IDs and positions are valid. The planner and LLVM lowering both run
the checker. No new executable IR, GC, hidden reference counting or runtime
allocation is introduced.

This covers direct uses of individual managed carriers, not arbitrary derived
pointers or the correctness of physical storage release.

## Exclusive write authorization

The permission model in `Permissions.lean` models a single
logical storage object as dead, idle, shared-read or exclusive-write. The
machine-checked transition and trace theorems establish that writes and releases
require idle storage, and obtaining another read permission preserves its
logical storage count. The reader count is a symbolic proof fact, not a
generated runtime reference count. Box, Vec and Buffer mutation use the generated
`permission_rules.hpp` table to authorize a write exactly when the inferred
target is not read-only and no other live overlapping carrier exists.
`write_permission_sound` proves that accepted facts admit an exclusive write
in the abstract permission model; `write_permission_complete` proves that
unrestricted, non-overlapping access is accepted. The existing C++ inference of
may-alias relations and liveness (including CFG merges and call arguments) is
still trusted. This is authorization from inferred facts, not a proof of those
facts or of general ownership and release. `hiss explain` reports the number
of checked Box, Vec and Buffer write operands, including inferred mutable call arguments.
The storage-count lemma is an abstract cost property, not a proof of optimal
native allocation or zero-copy code generation.

## Managed boxes and raw memory

The [allocation example](../examples/allocation.tp) uses two independent lifetimes.
A `Box[T]` is a managed storage leaf. Its constructor creates a fresh identity,
and plain payloads support value reads and exclusive writes. With managed
payloads the identity analysis follows variant and struct projections, calls,
receiver outputs and control-flow joins. Each dereference normally borrows.
The certificate identifies non-owning slots and retains the corresponding
owner operands until frame cleanup. An iteration cannot replace an operand
while a dependent loan survives, including a loan through another Box.

Returning a payload or moving it into another Box propagates a demand for
ownership back through nested dereferences. Each move requires a local owner,
disjoint payload fields and no conflicting live reference or Task reader.
The verifier grounds the origin facts used for Box cleanup and checks the
move, loan and retention sets. LLVM invalidates matching aliases, frees only
the shell on extraction and recursively drops children on ordinary release.
One self-edge uses a loop for linked lists. Branching and mutually recursive
drops can still use stack proportional to depth. The guarded cleanup path
handles managed boxes. These checks are C++ implementation rules. The Lean
theorems do not establish correctness of recursive drop generation.

Run `taipanc examples/ownership.tp --explain-memory` to inspect owner
retention and transfers. The JSON report records `box_borrow`, `box_adopt`
and `box_extract` at their source locations. Each entry denotes a static
operation, including sites that execute repeatedly inside loops.

A manual allocation produces a raw pointer outside that release plan.
Pointer origin summaries propagate offsets, writes by `copy` and `fill`,
and deallocation through calls. They reject known local storage at a deallocation
site. These checks do not prove bounds, allocation provenance, exact-once free
or absence of use after free for unsafe code. No new Lean theorem covers the
allocator or the LLVM implementation.

## Buffer bounds certificates

For each function with byte accesses, the planner propagates inclusive
intervals for `i64` indices, `u32` bytes and Buffer lengths. A binding copies
the interval of the assigned value, so rebinding does not change an earlier
snapshot. The analysis merges alternatives, widens expanding loop bounds
and refines eligible comparisons on the selected branch. A comparison can
refine a binding only for an unchanged local read in the current block.
Address-taken bindings, unknown call results and unsupported expressions
lose precise bounds.

The entry row starts unconstrained. The checker replays the transfer from
each certified row and requires every feasible outgoing state to fit the
successor row. It recomputes the direct access sites and checks the exact set
before LLVM lowering. For a direct load, the index interval must be
nonnegative and its maximum strictly below the minimum length. A direct
store also requires a byte interval inside 0 through 255. The separate
permission, lifetime and cleanup checks still apply. Missing evidence,
more than 262144 interval cells per function or a worklist exceeding 32
visits per block on average leaves runtime checks in place. Inconsistent
evidence is an internal diagnostic.

`BufferBounds.lean` proves the access rule assuming the intervals cover
the concrete operands. It also checks interval merge, widening and
narrowing properties. The C++ transfer functions, TIR semantics, allocation
and LLVM lowering remain trusted. `--explain-memory` reports static sites
as `Buffer bounds: proven=N; runtime checks=M`.

## Structured execution lifetime certificates

The `suspend` effect includes `std.time.sleep`, `sleep_ms`, cooperative
yields, descriptor waits, byte I/O and scoped task joins. The caller
inherits the effect. A timer wait alone does not require heap allocation.
This flag records potential suspension and does not guarantee nonblocking I/O.

`Execution.lean` defines a transition model for each static creation site of
an Executor or Task. The abstract state is a conservative mask of possible
inactive/active states. Unlike definite initialization, this is a may-analysis:
the planner unions predecessor masks, and the independent checker verifies
that outgoing states are included in successor facts.

| Operation | Inactive | Active | Either |
| --- | --- | --- | --- |
| Start | Active | Reject | Reject |
| Use | Reject | Active | Reject |
| Guarded scope cleanup | Inactive | Inactive | Inactive |
| Explicit Task.join() | Reject | Inactive | Reject |
| Require quiet | Inactive | Reject | Reject |

The native checker projects existing TIR creation sites and fresh handle
bindings, resolves each Task to its Executor, requires the Executor to be
active at submission, and requires all possibly active children to be joined
before Executor cleanup. Creation slots cannot be reused while active and all
sites must be inactive on a normal return. This covers nested scopes, early
returns, branches and arbitrary loop iterations. `run_sound`,
`included_sound` and `path_sound` prove the abstract mask transitions and
path composition. The runtime's actual scheduling, join synchronization,
thread progress, capture ABI and generated LLVM are still trusted.

`TirTaskJoin` records both the local handle and its creation site. Replay
checks that they agree and that the result matches the callback type.
`join_consumes` and `no_double_join` prove the abstract step consumes a
live handle and permits subsequent guarded cleanup. An explicit join
requires a definitely active handle, including after a branch or loop.
The callback stores scalar results in the submitting function's frame
when the site has an explicit join. The caller waits before loading that
field and releases the frame's managed arguments afterwards.

### Task captures and synchronized access

The hosted [Task subset](executors.md) shares Buffer, Vec and str payloads and
supports nested plain structs. The execution checker revalidates argument
and result types and rejects mutable and consuming parameters. The managed
checker also checks the target's transitive write summary. For example, a
write through a helper's borrowed return can be detected even when the
frontend cannot infer the write directly from a parameter name.

The alias certificate appends a reader for each managed Task access and
for captured vectors of borrowed or native records. A separate marker makes
only the native paths exclusive. Submission links these markers to the possible
aliases of the captured fields, including slice backings and parent vectors.
The parent and sibling tasks cannot even read an exclusively borrowed path.
A helper that submits such a child advertises an exclusive access in its
write summary, including when the argument was an indexed child. This keeps distinct input fields separate.
Rebinding updates ordinary carrier edges. An explicit join removes only
its own reader. Scope cleanup removes the remaining readers at block ends
and loop exits. A reader surviving on either branch still prevents mutation.
Before a write, the checker requires the target to have no reader edge.
Task reads also feed the enclosing function's access summary, so the caller
must check whether separate parameters can refer to the same object.

The physical lifetime checker projects a separate frame slot for each
managed argument, even if several arguments refer to the same allocation.
Submission copies identities into inactive slots. Each explicit or lexical
join drops that frame's slots after completion, before ordinary scope
cleanup. A previously joined slot is empty. This retains temporary arguments
and old values across parent rebindings. A release is direct only if all
incoming states agree that the slot holds the last reference. Otherwise the
backend keeps the required runtime checks. Executor and Task handles still
follow their separate execution plan.

[`Mutex` and `RwLock`](specification.md#sync) share the identity of the
lock across aliases and Task frames. The TIR checker tracks the acquisition
site, original owner, binding and access mode on each reachable edge.
Incoming states must agree. An exclusive guard on plain data reads the
matching binding immediately before unlock. A managed guard ends the
original borrow instead. No return may retain a guard. The checker propagates possible suspension,
Task operations and lock acquisition through the Taipan call graph to
exclude these operations inside a guard. This is a C++ check. The Lean
identity and release results below do not prove pthread behavior, foreign
code, progress or the correctness of TIR projection.

`ManagedIdentity.lean` proves abstract reader coverage for submission,
reference propagation, fresh rebindings and join, and proves that excluding
reader edges excludes writes to the identities covered by those readers.
This assumes sound access summaries and alias projection, fresh identities
distinct from every retained object and correct synchronization at join.
Unsafe FFI and thread safety of external handles remain outside the proof.

<a id="managed-locks"></a>

#### Owned Buffer, Vec and Box payloads

At construction and replacement, `libmemprove` checks the incoming identity's last use.
It follows aliases through calls, field projections and control flow. A
live view, another use of any matching carrier, a borrowed input or a Task
still retaining that identity prevents transfer. Even a Task argument its
worker never reads retains a cleanup obligation until join. Reassigning the
source to a fresh value is legal. A sibling field with a different identity
can still be read.

The managed identity certificate lists possible aliases for each move and
borrow end. The verifier reconstructs the lists. LLVM deactivates matching
slots and clears matching fields while leaving siblings intact. A candidate
holding a different allocation on another branch keeps its cleanup. Where
physical specialization applies, replay checks that no old carrier or input
pin retains the transferred identity. Other paths use guarded RAII with the
same checked transfer lists.

A writer can mutate the contents or replace the entire payload. In TIR,
`SyncReplace` takes the original lock and a same-typed last-use value.
The next instruction must install its result in the active guard binding.
The backend updates the protected handle under the existing lock, then
retires the old version through ordinary RAII. At every exit a writer
reads the current binding and a reader ends the original borrow. The final
lock owner destroys the last child and then the lock.

A protected Vec slice pins its backing version in the guard's cleanup
scope. A replacement can therefore coexist with views of an earlier
version. In-place writes still require the affected views to be dead.
The transfer checker marks every guarded Vec version and follows alias
edges through views, assignments, sub-slices and function returns. At
unlock it rejects live guarded views, including those of retired versions.
A slice variable declared outside the guard may be used entirely inside it.
Ordinary array snapshots and detached Vec values keep their existing
semantics. The protected handle itself cannot escape or be given to a Task.
No lifetime counter or payload clone is added by replacement.

In `BufferLifetime.lean`, `lock_alias_cleared` proves that a covered slot
cannot retain the transferred identity and that unrelated identities survive.
`lock_child_once` assumes a valid pinned borrow trace and proves that the
transfer and borrows neither allocate nor release the child, with one child
release over a complete lifetime. `lock_replace_once` treats the retiring
and incoming identities separately. For distinct identities, a remaining
pin defers release of the old child until its carriers drain. Under the same
borrow assumptions the new child is released once over its complete lifetime.
The C++ projection, coverage of aliases and correspondence to generated code
remain trusted.

On a host with Clang ThreadSanitizer, run
`TAIPAN_TEST_TSAN=1 ctest --test-dir build -R 'native_(executor|sync)_pipeline' --output-on-failure`
to instrument generated LLVM functions and the C runtime in a separate test.

## Release guards and abstract last-alias cost

`Release.lean` models the current backend decision for one logical heap
identity. Start with `active && heap`, then exclude each other carrier if it
is active and denotes that same identity. A finite fold is equivalent to
requiring that no retained active alias exists. For a finite list of carriers
of one identity, processed once in order, the formal `releases_exact` theorem
gives zero releases if an external alias remains or the list is inactive,
and exactly one release otherwise. It includes duplicate leaves.

The backend uses the shared `analysis/release.hpp` Boolean combinators to
emit the same LLVM Boolean operations. Compile-time assertions exhaustively
compare their Boolean interpretation with Lean's generated truth tables.
This formalizes the release guard, conditional on correct activity, heap flags,
identity equality, carrier enumeration and runtime release behavior. It does
not prove that physical allocation identities are correctly recovered, that
all allocations are eventually released, or that LLVM implements all of the
abstract lifetime semantics.

## Managed arrays, vector records and borrowed fields

The [container example](../examples/managed-containers.tp) illustrates three
different contracts. Each Buffer array index is a field path. Constant indices
use the same negative-index normalization as code generation. A variable index
can select any element. An update conservatively joins the old and new origins
at every possible destination. The guarded RAII path retains aliases through
element replacement, slice backing storage and return.

A record vector applies a policy to each field. Ordinary managed fields use
typed snapshots. Native `@resource` leaves move at the final use of a local
owner. The checker rejects live aliases, duplicate paths, borrowed inputs
and attempts to adopt an indexed loan. An indexed read or iteration pins the
vector and borrows only the native leaves. Pop detaches the record and
transfers those leaves. The move certificate lists the possible carriers.
The backend checks their identities on the executed path and tracks native
drop permission separately, since even zero can be a valid handle. Replacement
and vector destruction invoke the declared releaser. No clone callback is
available for native records.

A Slice field carries its input field path or a local construction site in the
managed identity analysis. The slice pass checks ordinary and receiver returns
against these origins. Backwards field demand prevents reuse of a local backing
slot across an outstanding loan. The same alias edges constrain mutation and
unlock. For Vec, the empty path denotes the owner. Nonempty paths summarize
the possible backings of each Slice field across rows. A store joins origins
and alias edges into a local binding. Read and pop preserve those origins.
Replacement and pop do not subtract origins, which can conservatively prolong
a loan. A store through a bare borrowed Vec parameter is rejected. Slicing and re-slicing keep the outer backing at the empty
path and propagate the inner view paths separately. A nested vector of
borrowed rows uses ordinary snapshot storage. A nested vector with native
descendants moves as one handle. Indexing borrows that handle, and pop
detaches it. The owner stays pinned even when an indexed child goes into
a Task frame. The frame has no drop obligation for that child.

Box, Mutex and RwLock can directly own these vectors at any supported
vector depth. The wrapper has a distinct owning handle. Nonempty view
paths forward the original backings through creation, dereference, guard
acquisition and replacement. Storing rows with views through a write guard
extends the backing set of the lock identity. The flow state maps each
possible lock origin to relative row paths. Every alias, including a
projected or returned handle, observes those additions. Rebinding a place
changes the identities it reaches without discarding another alias's loans.
Native-only rows have no such write-back requirement.

For a lock parameter, `Summary::lock_borrows` records the destination
parameter, path to the lock and row field together with the input parameter and path that
supply the Slice. For example, `relay(pair, lock)` can add a dependency
on `pair.second` without keeping `pair.first` live. At a call, inference
substitutes the actual argument paths and joins their possible origins
and aliases into the lock binding. The old paths remain possible after
conditional calls and replacements. A lock passed on by another function
exports the composed relation through the same recursive fixed point.
A backing local to any intervening frame cannot be exported. Pass the
Slice itself across that boundary.

Replay checks the path types, write permission and coverage of the
reconstructed effects. The incremental contract digest includes the
relation even when read and write sets are unchanged. The text memory
report lists the edges and JSON exposes them in each function's
`lock_borrows` array. The optional `lock_fields` prefix describes the path
from the parameter to the handle. The `fields` path starts at the row.

Task submission applies possible lock updates immediately. The frame
retains descriptors for cleanup, while the logical loan covers only the
lock fields the child may access. An update must not overlap a pending
Task access to that lock. If the writer and reader come from separate
formal paths, `Summary::lock_conflicts` records their required separation.
Each call substitutes the actual handles, including aliases within one
record. Both explicit joins and cleanup joins remove pending tasks.
Backing dependencies stored in the lock survive the join. Branch merges
conservatively retain possible identities, accesses and backings.

Borrowing a boxed native vector into a Task reserves the box until join.
For a shared lock, the generated lock mode serializes native reads while
leaving the source binding read-only. Unlock retires the matching pinned
operand slots and rejects surviving native loans and protected views,
including projections of earlier payloads. A detached pop result can
outlive unlock if its fields have no outstanding protected loans.

[Containers.lean](../libmemprove/proof/Containers.lean) proves that valid
traces of one native identity preserve the owner while readers are active
and count exactly one release if the trace ends released. It also proves
the last-use predicate, coverage under weak updates, the caller-origin
condition for escaping views and conservative selection for fixed array
updates. The nested model accounts for each identity on store, replacement
and detach. Projection preserves backing coverage. The Task model proves
shared-read and exclusive access rules, and that joining one task cannot
cancel a remaining exclusive loan. The wrapper model proves preservation
of the ownership count and forbids detachment during a live loan. It also
proves backing coverage after guarded updates, exclusion of native shared
reads and absence of live protected loans on successful guard exit.
For each destination field, the call model proves composition of path
substitution, conservative coverage after a call, exclusion of callee-local
backings and rejection of edits to a live overlapping backing.
The lock model proves that alias updates cover both old and new sources,
that unrelated fields are unchanged, and that a pending read conflicts
with a write precisely on the same abstract handle. It separates physical
retention from logical reads and preserves conflicts across forwarding.
Proof-enabled builds compare the generated decisions with the
header used by both inference and replay. These results assume sound alias,
liveness and origin facts and faithful runtime operations. They do not prove
that every execution terminates or releases its resources, or verify the
C++ analysis, LLVM lowering or external release functions end to end.

## Array logical value identity and shared backing

`Identity.lean` models reaching logical origin sets for bindings. Its
theorems establish conservative set inclusion and joins, rebind preservation
of other bindings, alias identity preservation, and equality of two covered
origins when their fact is a singleton. The path theorem composes these checked
steps and inclusions along finite paths. The C++ planner now retains its origin-set facts for each Array
value and for each binding at block entry in `ArrayIdentityFacts`. The
independent checker verifies entry origins, each read/rebind, all joins and
edge inclusions, and the backing decision:

- Sharing another root requires a singleton reaching origin of the same
  Array type. A value root must be defined before the consuming value.
- A read with multiple incoming origins may retain only its own stable
  snapshot, not claim an arbitrary predecessor's backing.
- A value root cannot be reused as a once-initialized backing if its
  definition lies in a cyclic CFG component. Parameters are stable roots.
- A missing backing claim keeps the existing conservative snapshot path.

The model is for the present value-semantics Array storage optimization.
The separate managed identity model below handles mutable resource leaves.
Set operations, cyclic component
classification, origin projection (including addresses), and lowering are
trusted. It verifies correctness conditions of the optimization; the
abstract singleton property does not prove globally minimal copies.

## Managed field identity and interprocedural summaries

`ManagedIdentity.lean` extends the abstract origin model to field carriers
(`binding or value slot, field path`). Replacing a field changes only the
destination subtree; sibling fields and other bindings retain their identities.
The model proves field update coverage, reference-copy and fresh-identity alias
rules, alias union at CFG merges, monotonic liveness, grounding of owner
facts from source seeds, and substitution of a
callee's parameter-field or fresh-output dependency into the caller's facts.
The fresh rule assumes a new identity distinct from all other live objects.

The existing C++ aggregate inference produces an immutable
`managed::Certificate` shared by Analysis and MemoryPlan:

- Per-value symbolic origins and owner candidates, and per-block incoming
  field origins. Origin labels distinguish parameter leaves from local
  production sites. A call substitutes the actual argument field origins.
- Per-block may-alias relations, reconstructed in deterministic carrier order.
  Relations are symmetric and reflexive, not necessarily transitive across
  conditional paths.
- Per-block backward liveness demands, with live fields tracked separately.
- Per-function input-field access/write summaries and output dependencies,
  including both normal return and an updated receiver. Fresh output labels
  preserve sharing between the two results without growing indefinitely in
  recursive functions.

The inference still solves the existing local and interprocedural fixed
points. The verifier validates summary shape and origin references, replays the
local transitions from each supplied entry, checks each incoming/outgoing CFG
inclusion, recomputes required liveness from successor facts, and verifies
that the summary covers the return, read and write obligations. It also
rechecks mutation conflicts using the certified alias and liveness facts.
Owner candidates that exempt the current carrier are grounded from entry and
read seeds with an owner-only fixed point; circular owner claims alone do not
justify this exemption. The local C++ transfer rules are shared; the verifier
does not rerun the full origin, alias, liveness or call-summary fixed points.
A separately supplied plan must carry valid
certificates before LLVM lowering. Foreign summaries are derived from the
existing trusted external contracts.

This applies to Buffer and native `@resource` leaves in ordinary/nested
structs, including tracked derived pointers, function calls, recursive
summaries, rebindings and changed receivers. Immutable string/sum-type
carrier availability is still handled by the existing availability checker,
not this mutable-resource identity model. The abstract origin labels may
identify static sites that execute repeatedly: equality of those labels is
not proof of equality of dynamic heap addresses.

The Lean theorems characterize abstract transfer, inclusion and substitution.
The TIR projection, correctness of the chosen fresh/borrow classification,
owner exemptions, parameter alias assumptions, external contracts, C++ set
operations, and the physical heap/backend remain trusted. This is not a
machine-checked proof of the complete C++ alias inference algorithm or
unconditional absence of all memory errors.

## Physical lifetimes across calls and struct fields

`BufferLifetime.lean` proves conservation of allocations and releases for
one dynamic resource identity. A carrier replacement releases its old
allocation only when neither another live carrier nor the replacement
retains that identity. A copy of a live handle is not an allocation.
For a complete normal trace starting and ending with no carrier, one
allocation implies exactly one release. The generated release truth table
is checked against the native table in proof-enabled builds.

Each C++ certificate records which live managed fields (including Buffer,
Vec, Box, locks and native `@resource` wrappers)
refer to the same identity at each block entry. Structs are traversed in
field order, including nested structs. A native wrapper is one identity
regardless of how many fields represent its handle. Allocating or adopting
creates a distinct identity on each execution. Relabeling by first live
occurrence makes loops converge without merging overlapping instances.

The original input identities stay pinned throughout a call, even if their
parameter bindings are reassigned. Each normal return records one joint row
for all managed result fields and the updated receiver. Each column points
to an original input field or a fresh group. The caller substitutes its
actual argument identities, which may coincide, and introduces one new label
per distinct fresh group. The worklist starts with empty return sets and
revisits callers when new outcomes appear, including through recursion.

For example, `Document.replace` in `examples/managed-structs.tp` returns
the same new Buffer that it places in the receiver. Its report includes
`result <- fresh #1 self.1 <- fresh #1`. The caller inherits one cleanup
obligation. In `--explain-memory`, borrowed and fresh counts sum distinct
groups within each alternative. These are static descriptions of possible
returns. Group numbers are local to a row.

The checker validates field types, labels, input pins, all CFG edges,
callee certificates and return rows. Output identities are retained before
terminal cleanup. Every normal return must drain all local carrier slots.
The LLVM backend checks the slot and field order. It emits a direct free or
typed releaser when all covered states require one, skips the release when
all retain it or the slot is inactive, and emits the existing alias check
for mixed decisions. String fields always retain their dynamic guards.

Lean proves that pinned identities survive, a drain of duplicate fields
releases an unretained identity once, unanimous decisions agree with each
covered event, and a single fresh allocation handed through valid adjacent
traces is released once when the final owner finishes. These results assume
correct projection, actual path coverage, identity equality, valid unique
native adoption, a matching releaser and normal execution. The C++ worklist,
foreign libraries, allocator and LLVM lowering remain trusted.

The checker limits each routine to 128 resource leaves across carrier slots,
128 partitions per block or intermediate step, 128 return rows and 4096
total entry partitions. Unsupported transfers, including indirect memory
operations and tagged managed carriers, keep
guarded RAII. The same applies to callers that require an unavailable
summary and recursive calls with no established returning path. Raw handle
projections and external calls still rely on the existing unsafe contracts.
The certificate adds no runtime control block, payload copy, GC or hidden RC.

## Trust boundary

The C++ inference engines produce facts; the native certificate gates run
both in `plan_memory` and immediately before LLVM lowering. The proofs
formalize the abstract rules and path reasoning, not the compiler as a whole.
TIR projection, complete type checking, physical heap identity, unsafe pointer
validity, foreign contracts, general resource leak freedom, scheduling synchronization,
the concrete alias/liveness abstraction and native code semantic preservation remain
outside the proofs. Release and execution guards add no runtime language or
reference counting.

## Build modes

Use a Lean 4.19.0 host distribution (pinned for reproducible proof checking):

```sh
cmake -S . -B build -G Ninja -DTAIPAN_MEMPROVE_LEAN=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

The compiler also searches the Taipan-local toolchain directory
`~/.local/share/taipan/toolchains/lean-4.19.0-linux/bin`.
Otherwise set `-DTAIPAN_LEAN_EXECUTABLE=/path/to/lean` if Lean is not on PATH.
`ON` requires the pinned host toolchain and successful proofs and rule-table
comparison. `AUTO` (default) verifies them when the toolchain is available.
`OFF` skips Lean at build time, using the same checked-in rule table without
revalidating it. All three modes execute the same native C++ checker.
`taipanc --explain-memory` and `hiss explain` identify whether the build ran
Lean verification; a failed proof or mismatched table cannot silently fall back.

To build or test the middle-end without LLVM, LLD, ICU, Hiss or the generated
runtime:

```sh
cmake -S libmemprove -B build-memprove -G Ninja -DTAIPAN_MEMPROVE_LEAN=ON
cmake --build build-memprove --target memprove_certificate_tests
ctest --test-dir build-memprove -R '^memprove_' --output-on-failure
```

The Lean toolchain is needed only at build/proof-development time. Neither the
compiler host nor generated Taipan executables link its runtime. Proof sources
are checked with warnings treated as errors (including sorry); the theorem
dependency reports contain no sorryAx. The certificate tests also reject forged
entry/join facts, malformed certificates and read/address before initialization,
exercise concurrent native checking, and check the ELF's dynamic dependencies.
When changing finite rules, regenerate the corresponding
committed header with:

```sh
cd libmemprove
lean -DwarningAsError=true --run proof/Initialization.lean src/analysis/initialization_rules.hpp
lean -DwarningAsError=true --run proof/Containers.lean src/analysis/container_rules.hpp
lean -DwarningAsError=true --run proof/Permissions.lean src/analysis/permission_rules.hpp
lean -DwarningAsError=true --run proof/Execution.lean src/analysis/execution_rules.hpp
lean -DwarningAsError=true --run proof/Release.lean include/analysis/release_rules.hpp
lean -DwarningAsError=true --run proof/BufferLifetime.lean src/analysis/buffer_lifetime_rules.hpp
lean -DwarningAsError=true --run proof/BufferBounds.lean src/analysis/buffer_bounds_rules.hpp
```

## Formal model roadmap

1. Extend managed identity to immutable strings, sum-type resource leaves,
   general borrowed views and explicit transfer contracts.
2. Prove completeness of the native return projection and worklist, including
   recursive call summaries and concrete allocation identities.
3. Extend the model to regions, storage placement/reuse, derived pointer
   lifetimes, exclusive Task transfers and suspension boundaries.
4. Verify allocation/copy costs and resource-leak properties against
   explicit operational semantics.
5. Reduce the trusted boundary with verified projection and lowering or
   translation validation.

The formal foundations draw on
[region inference](https://doi.org/10.1006/inco.1996.2613),
[Mezzo permissions](https://gallium.inria.fr/~fpottier/publis/pottier-protzenko-mezzo.pdf)
and [RustBelt](https://people.mpi-sws.org/~dreyer/papers/rustbelt/paper.pdf).
They motivate the design rather than certify Taipan by association. No GC,
hidden RC or implicit managed-payload copies are introduced. A formal cost
model must name the resources measured; it cannot promise globally optimal
placement for arbitrary programs.
