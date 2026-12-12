# Memory and resource management: compiler-inferred RAII

Taipan adopts RAII as the default resource-management principle. Successfully
acquiring an owned resource establishes a cleanup obligation associated with
that resource's lifetime. The compiler tracks and discharges the obligation;
ordinary safe code does not manually pair allocation with deallocation.

This follows the resource-handle approach in the C++ Core Guidelines, especially
[R.1](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rr-raii),
[R.3](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rr-ptr),
[R.12](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rr-immediate-alloc)
and [C.36](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rc-dtor-fail).
The language surface remains Taipan's struct/proto/generic/attribute model.

## Adopted principles

1. Owned resources have deterministic lifetime-based cleanup. The compiler must
   establish who is responsible and emit the matching cleanup exactly once on
   supported normal control-flow paths. Memory, file handles, sockets and lock
   guards can follow the same principle; mentioning a resource category does not
   introduce a standard-library API for it.
2. Assignment retains the established logical-value/binding semantics. `b = a`
   neither consumes `a` nor clones its payload and does not create a second
   independent cleanup obligation. Mutability is inferred from operations and
   allowed only when accesses do not conflict with live references.
3. A resource must outlive every valid reference to it. Cleanup cannot be tied
   blindly to one variable name when another binding still observes the resource.
   Returned owned resources pass responsibility to the caller; borrowed inputs
   are not released by the callee. Proven lifetime dependencies govern shared
   managed returns and changing receivers.
4. Resource lifetime and storage placement remain separate decisions. Scalars
   and suitable values can use registers or inline/stack storage; an owning
   handle can manage a heap payload or an external native resource. RAII does
   not select a storage strategy or require one heap allocation per object.
5. Aggregate cleanup is derived from its resource fields, preserving alias facts
   and avoiding duplicate releases when fields share a logical resource. Borrowed
   views do not independently release their backing resource.
6. External ownership is adopted at an unsafe boundary using the existing
   `@resource(release_function)` contract. The binding author supplies the release
   operation and valid native ownership/ABI guarantees; safe callers use the
   resulting managed value. A raw pointer alone does not establish ownership or
   a releaser. Manual memory operations and direct FFI remain unsafe.
7. Automatic cleanup must not propagate a recoverable failure. If releasing or
   finalizing a resource needs an error that callers must handle, the binding or
   library needs an explicit operation for that result. This principle does not
   introduce exception, close, flush or destructor syntax or claim that the
   current compiler proves arbitrary release functions cannot fail.
8. No GC, hidden reference counting, automatic payload clone or copy-on-write is
   an implicit fallback. If a safe lifetime/access plan cannot be proved within
   the supported model, diagnose it. General safe code must not acquire manual
   ownership/lifetime bookkeeping merely to make the implementation convenient.

## Implemented behavior

```taipan
def main() -> None:
    current: Buffer = Buffer(4)
    saved: auto = current
    current = Buffer(8)
    print(saved.length())  # 4
```

The old Buffer remains available through `saved`; rebinding `current` does not
release it prematurely. The compiler's existing cleanup releases owned payloads
when their final retained carrier is discarded. There is no new move syntax or
reference counter behind this example.

| Area | Current implementation |
| --- | --- |
| Buffer and immutable strings | Generated cleanup with statically bounded carriers and active flags |
| Native resources | Existing `@resource(releaser)` adoption and compiler-generated release calls |
| Ordinary/generic resource-containing structs | Recursive cleanup of active resource leaves; inferred alias/return dependencies |
| Reassignment, carrier reuse and normal/early function return | Retained-alias checks and cleanup paths |
| Borrowed inputs and returned resource aliases | Existing inferred responsibility/lifetime rules |
| Lexical block/loop exits and statement temporaries | Explicit cleanup points in TIR/MemoryPlan, lowered with retained-alias guards |
| Independent named bindings in an exited scope | Carriers discarded in reverse declaration order |
| General last-use cleanup, aggregate/parent/context order | Not a general guarantee |
| Partial initialization, recoverable unwinding, task cancellation | No general guarantee; language/control-flow contracts still need design |

Named resource bindings are cleaned at the end of their lexical block: function
bodies, if/elif/else bodies, match arms, unsafe blocks, loop bodies and loop-else
bodies. Each completed loop iteration cleans its locals. Break and continue
clean the scopes they exit before transferring control; they retain enclosing
loop state. Normal and early function return retain the returned value and
updated receiver before discarding remaining carriers. Borrowed inputs are
excluded from callee release.

Temporary resource carriers are cleaned at the end of the statement after its
result has reached a named binding/caller. If/while condition temporaries are
cleaned after computing the boolean, before branching, including false conditions
and short-circuit paths. A match scrutinee and a for iterable remain available
through their compound statement. An untaken definition has an inactive flag.
This prevents stale intermediate handles from pinning replaced resources until
function exit. Reassignment retains the incoming value before discarding the
old carrier; aliases preserve the old value as in the example above.

Cleanup visits nested scopes before their enclosing scope, and named bindings
within a scope in reverse declaration order. Temporary carriers are discarded
before the scope's named bindings. These are carrier rules: another active alias
may delay a resource's actual release beyond the binding's original block.
For example, assigning a local resource to an outer variable keeps it alive;
exiting the inner block does not free it. Aggregate leaves retain the current
recursive cleanup implementation; no general field-order or native
parent/context dependency contract is introduced.

A reference's last read can end an access conflict without being the destruction
point of the underlying resource. `last_read` in the memory report is not a drop
schedule. Abort, process termination and foreign unwinding do not promise cleanup.

See [resources.md](resources.md) and [managed-aggregates.md](managed-aggregates.md)
for the implemented ownership and unsafe-binding limits.

## Compiler boundary and verification

The independent [libmemprove middle-end](libmemprove.md) owns these analyses.
The Lean model establishes definite binding initialization and direct managed
carrier availability across TIR CFG paths. The C++ checker validates carrier
uses and cleanup events, and Buffer mutation uses the Lean-derived exclusive
write rule (rule tables are revalidated in proof-enabled builds).
The checker also validates TIR value definitions, structured execution scopes,
and Array logical backing identities; the backend uses the verified Boolean
release guard model. Buffer and native managed fields have a field-sensitive
origin/alias/liveness certificate with interprocedural return and access
summaries. Physical lifetime certificates track borrowed parameter roots,
fresh result groups and aliases between returned fields and updated receivers.
Lean proves per-identity conservation for valid handoff traces. LLVM can
omit or directly emit proven Buffer and native resource releases per field.
The concrete projection and general physical resource release have not yet
been formalized end-to-end.

TIR lowering records resource cleanup points between instructions on the paths
that leave scopes or finish temporaries. MemoryPlan validates their positions and
resource operands; LLVM lowering discards the corresponding finite carrier slots
using the existing alias comparisons and active flags. Return paths also retain
output resource leaves. There is no extra IR, runtime control block, GC or hidden
RC. The frontend remains usable without LLVM. `--explain-memory` lists cleanup
block/instruction locations and candidate value/binding IDs, plus physical
certificate counts and joint ownership outcomes. Where static proof cannot select a release,
existing alias guards defer physical release at those locations.

`raii_pipeline` checks scope plans, loop exits and invalid cleanup metadata.
`native_raii_pipeline` uses an independent C audit for release order/counts and
wrapped malloc/calloc/free for exact live Buffer/string allocation counts at
scope boundaries. It exercises retained outer aliases, nested control transfers,
owned/borrowed returns, generic managed fields, string-only Optional/enum cases,
normal ELF and ThinLTO, LLVM/object output at O0/O3 and the complete runtime under
ASan/UBSan with leak detection. Existing resource/aggregate tests also cover
changing receivers and C/C++ release functions.

## Remaining boundary

General last-use optimization, aggregate release order and external parent/context
dependencies need further design. Partial initialization, recoverable unwinding,
task cancellation, thread-affine release and recoverable release errors are not
implemented as general guarantees. Existing `@resource(...)` stays the approved
binding spelling; user destructor syntax, new ownership keywords and an error
mechanism are not finalized by this scope-cleanup implementation.
