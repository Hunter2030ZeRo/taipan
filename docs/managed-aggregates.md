# Managed fields in ordinary structs

Managed fields follow the [compiler-inferred RAII policy](memory-management.md).
Carrier cleanup includes lexical block exits, loop transfers and function returns.
General aggregate field order and native parent/context dependencies remain pending.

Ordinary structs can contain immutable `str`, `Buffer`, native `@resource`
wrappers, and nested structs containing those values. They need no additional
ownership or lifetime annotations:

```python
struct Document:
    name: str
    data: Buffer
    def buffer(self) -> Buffer:
        return self.data

current: auto = Document("first".upper(), Buffer(2))
current.data.write(0, 7)
saved: auto = current
current.name = "second".upper()
current.data = Buffer(2)
print(saved.name)          # FIRST
print(saved.data.read(0))  # 7
```

The snippet illustrates a function body; see the complete
[example](../examples/managed-structs.tp). Existing `struct`, `proto`, generic,
constructor and member syntax is unchanged. This does not make ordinary structs
C ABI aggregate values.

## Sharing and field updates

A struct snapshot contains handles to its logical resources, not deep copies of
their native payloads. Replacing a field produces a new struct value. Existing
snapshots retain the previous field value. Backend cleanup recursively enumerates
active resource leaves and retains aliases through normal/early return, receiver
updates, reassignment and loop-slot reuse.

Changing a Buffer/native payload differs from replacing its handle. A write
conflicting with a still-observed snapshot of that resource is diagnosed. The
analysis uses field paths: observing `saved.name` or another independent Buffer
field does not automatically block a write to `current.data`. If two different
fields actually share a resource, their paths do not establish independence;
the underlying alias is still checked.

Calls carry inferred field access/write summaries. At a call boundary, overlapping
access through separate formal paths may be rejected conservatively; execution
order within the callee is not a general alias-disambiguation proof. Existing
primitive Buffer restrictions remain conservative as well.

The memory plan now carries the managed identity certificate with per-field
origin, alias and liveness facts, and access/write/return summaries. The
independent checker validates their transfer obligations before LLVM lowering.
See [libmemprove.md](libmemprove.md) for the abstract proofs and trust limits.

## Inferred managed returns

```python
struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value
```

Managed Buffer/native-resource/struct returns can now share resource leaves with
input parameters. The compiler solves return and changing-receiver dependencies
through the call graph, including recursive calls and generic instances. Dependencies
refer to logical resource fields rather than to a variable's current name. Rebinding
the input does not destroy an observable returned resource value.

Primary return values and updated receivers can refer to the same newly created
resource. Their inferred identities remain connected, so a returned Buffer alias
does not permit mutation behind another live receiver snapshot. Both returned
outputs are retained before callee cleanup. Immutable string sharing keeps its
existing carrier cleanup behavior.

This is an extension of the previous scalar Buffer/native-resource stage, which
rejected managed borrowed returns. No lifetime syntax or `transfer` keyword is
introduced. Source-level assignment still does not consume the source binding.

## Compiler implementation

`libmemprove/src/analysis/aggregate.cpp` works on the existing TIR. It computes:

* Mutable resource leaf paths and input/fresh origin dependencies.
* Finite return/receiver summaries, preserving possible shared outputs.
* Per-field access/write summaries and backward field liveness.
* Flow-sensitive carrier alias relations; re-executing an allocation/call site
  does not by itself make different loop iterations the same live resource.

Primitive Buffer/native checks continue to validate their operations. Generic
structs use the same analysis after existing frontend elaboration. Cleanup effects
remain transitive through resource constructors/calls; merely returning a borrowed
managed value does not acquire a new destructor obligation for `@no_alloc`.

LLVM lowering extends the existing local carrier slots/active flags to nested
struct leaves. It adds no GC, reference counter, payload clone, global owner
registry, extra IR, or heap control block. Internal carrier slots live for the
function and can be reused at their construction site. Generated scope-exit cleanup
clears their active flags without waiting until function exit; retained aliases
can keep a payload alive. Last read is still distinct from resource destruction.
Unsafe native adoption and
external release contracts retain the obligations described in
[resources.md](resources.md).

`--explain-memory` reports managed struct cleanup and zero-based resource return
paths. For example, a getter can report `resource return field aliases parameter
0 field.1`. Physical certificates additionally show joint ownership outcomes
for result and receiver fields. Repeated fresh labels in one row share one
cleanup obligation. A replacement of one such field preserves the other
aliases. String fields retain the existing runtime guard.

## Initial boundaries and verification

Enums, Optional and Result track managed fields by variant and field path.
The [ownership example](../examples/ownership.tp) also shows recursive Box
edges, repeated reads, and a return that consumes a local Box. [Managed containers](../examples/managed-containers.tp) include fixed arrays
of Buffer, vectors of records with clonable fields, and borrowed Slice fields.
The [mixed record test](../tests/native-loans.tp) combines a native handle,
a nested borrowed Slice and a Buffer. Inserting a row moves the handle at its
last use, propagates the view dependency and clones the Buffer. Indexing
borrows the handle. Pop transfers it while preserving the view dependency.
A Box whose payload owns resources cannot be copied into a vector or placed
under a lock. Managed aggregate addresses, raw pointer returns into
managed resources, long-lived native capture, parent/context destruction-order
dependencies and concurrent/asynchronous access remain separate work. The
representation fields of an explicit native `@resource` stay fixed and restricted
to scalar/raw-pointer values; wrapping managed fields in `@resource` is not a
general user destructor facility.

`frontend_aggregate_pipeline` verifies LLVM-free typing/formatting/generic shapes.
`aggregate_pipeline` verifies field-sensitive conflicts and return dependencies.
`native_aggregate_pipeline` exercises nested receivers, shared result/receiver
resources, recursive getters, loops, managed sums, recursive trees, read and transfer conflicts, C native handle
release counts, ELF/LLVM/object O0/O3, complete runtime ASan/UBSan, and Hiss
check/test/build/cache behavior. An independent frontend consumer also accepts
managed fields with LLVM discovery disabled.
