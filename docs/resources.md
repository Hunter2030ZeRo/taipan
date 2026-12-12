# Foreign resource contracts

These contracts are the native-resource foundation of Taipan's
[compiler-inferred RAII policy](memory-management.md). The lifetime and cleanup
limits below describe current executable behavior.

The initial resource contract uses the agreed ordinary attribute spelling:

```python
@resource(release_buffer)
struct NativeBuffer:
    handle: native.Handle*
    allocator: native.Allocator*

def release_buffer(value: NativeBuffer) -> None:
    unsafe:
        native.destroy(value.allocator, value.handle)
```

The release function takes the whole resource struct and returns `None`. It must
be a non-generic, top-level Taipan function. It can call imported C/C++ functions
inside `unsafe:`. Its name is reserved for compiler-generated cleanup; an ordinary
source call is rejected to prevent release followed by automatic release.

Resource representation fields currently support integer, floating-point, bool, char
and raw pointer values. This includes integer handles and multiple pointer fields
such as an allocator and its allocation. Resource structs must be nonempty. Their
representation is fixed after adoption: direct field assignment, receiver
replacement, and representation address-taking are rejected. Field reads require
`unsafe:`; safe consumers use ordinary methods/functions instead.

Constructing the wrapper adopts an externally owned resource and requires
`unsafe:`. The binding author must establish valid exclusive ownership, matching
allocation/release APIs, any required parent/context lifetimes and a representation
that distinguishes simultaneously live owned resources. Two independently owned
native reference-count tickets with identical representation are outside this
initial unique-resource contract. Pointer validity, native implementation behavior
and correct ABI declarations remain unsafe boundary obligations.

## Bindings, access and cleanup

```python
first: auto = create(10)
saved: auto = first
first = create(20)
first.add(2)
print(saved.read())  # 10
print(first.read())  # 22
```

Assignment shares a resource; it does not clone its native payload or consume the
source binding. Rebinding denotes another resource. The old resource remains
alive while another carrier refers to it. A mutation conflicting with a live read
reference or a pending value is diagnosed. After conflicting uses end, mutation
through the remaining binding is allowed. Borrowed function inputs are not
released by the callee; newly owned return values pass cleanup responsibility to
the caller. Managed returns that alias inputs now use inferred field dependencies,
including through generic functions; see [managed-aggregates.md](managed-aggregates.md).

The compiler infers parameter access through calls, local aliases, methods and
raw handle projections. It tracks origins across control-flow joins and loops;
ambiguous dynamic resource versions can be conservatively rejected. Direct
managed-pointer returns, indirect escape and passing a managed pointer to an
external function without a `noescape` contract are rejected. The release
function is the designated destruction boundary and is exempt from that borrowing
restriction. A managed handle cannot be re-adopted as another resource when its
existing provenance is known.

LLVM lowering retains bounded function-local carrier slots and active flags.
The physical lifetime checker treats each adopted wrapper as a single resource
under the unique-representation contract above, even inside nested structs.
It tracks returns that share input handles as well as newly acquired handles.
When a release depends on the path taken, LLVM compares fixed representations
to retain aliases. The final owning carrier invokes the typed releaser once.
Carriers are discarded at
replacement/reuse, statement/condition temporary boundaries, lexical block exits
and normal/early function return. Break/continue clean exited loop-body scopes.
An outer alias or returned resource extends the resource lifetime beyond its
original binding's block. Independent named bindings are discarded in reverse
declaration order; this does not infer native parent/context dependencies or a
general aggregate field release order. Return values and borrowed inputs are retained. No payload cloning, GC,
reference counter, global resource registry, or extra heap control block is added.
Automatic release effects participate in transitive `@no_alloc` validation.
Cleanup during process abort/termination or foreign unwinding is not guaranteed.

## External pointer access

Bodyless external declarations can describe borrowed pointee access:

```python
@reads(source)
@writes(destination)
@noescape(source, destination)
@extern("C")
def copy_bytes(source: u8*, destination: u8*, size: u64) -> None

@read_write(handle)
@noescape(handle)
@extern("C")
def update(handle: native.Handle*, amount: i32) -> None
```

* `@reads(parameter)`: read-only access to the pointee and reachable storage.
* `@writes(parameter)`: writes without reading previous contents.
* `@read_write(parameter)`: reads and writes.
* `@noescape(parameter)`: no pointer/derived reference survives the call, including
  through return values, globals, other objects or asynchronous work.

These access declarations describe borrowing; they do not authorize freeing,
consuming, resizing or otherwise invalidating the supplied resource. All pointer
arguments without a declared access mode remain conservatively writable.
`noescape` is independent from access. Attributes can list several parameter
names; one access declaration per parameter is allowed. Unknown/scalar parameter
names, duplicate modes and contradictory declarations of one external symbol are
diagnostics. Writes do not prove complete initialization or valid bounds.
No attribute implies purity, thread safety, synchronization, or a correct native
implementation. Direct external calls always require `unsafe:`.

The compiler trusts external declarations. It does not infer ownership or these
contracts from a native function name or C `const`. Unannotated header imports
remain conservative. A C ABI binding can use imported opaque types in annotated
`@extern("C")` declarations; C++ implementations can expose that ABI while Clang
continues to own the bridge for existing `import cpp` functions. The frontend host
API also accepts normalized contracts in `ForeignFunction.contracts` without any
LLVM/Clang dependency.

## Example and initial boundaries

```sh
clang -c examples/resources/native.c -o /tmp/resource-native.o
build/compiler/taipanc examples/resources/main.tp --link-object /tmp/resource-native.o -o /tmp/resource-example
/tmp/resource-example
# 10
# 22
```

The same C ABI implementation is provided in `native.cpp` using C++ `new/delete`.
The native test compiles both implementations, exercises `import c` and
`import cpp`, checks release counts and failure/early-return paths, and runs ELF,
LLVM/object O0/O3, ASan/UBSan and Hiss check/test/cache scenarios.

This increment does not define `let/inout/sink` call syntax or a `transfer`
operation. Ordinary resource-containing structs and inferred managed returns are
supported as described in [managed-aggregates.md](managed-aggregates.md). Borrowed views,
external capture lifetimes, conditional ownership consumption, callbacks,
thread-affine cleanup and shared native reference-count ownership remain
unsupported. Existing C/C++ ABI restrictions in [interop.md](interop.md) still
apply. Unproved cases are diagnosed rather than handled by a GC/RC fallback.

`--explain-memory` reports trusted pointer contracts, inferred binding mutability,
the selected release function and cleanup strategy. Hiss continues to invoke the
same compiler pipeline and tracks contracts as part of their `.tp` source modules.
