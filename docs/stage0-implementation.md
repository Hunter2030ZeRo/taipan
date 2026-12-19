# Stage 0 implementation status

Stage 0 implements the scalar bootstrap, value and managed struct/proto paths and an
initial Non-Copy Buffer path, immutable Unicode strings and f32/f64 arithmetic.
It also implements tagged enums, exhaustive match statements and Optional values.
User generics and an initial unsafe raw-pointer path are implemented as described below.
It does not implement the whole Draft 0.1 language.
The specification now records the approved read-reference assignment rule and
first Buffer API; other unresolved syntax remains unimplemented.

## Implemented path

`Source -> Lexer -> AST + semantic annotations -> TIR -> LLVM IR -> object -> ELF`

TIR is the sole compiler IR. Memory analysis and planning consume TIR before
LLVM emission; their results describe that same TIR rather than creating a
second representation. LLVM itself uses SSA form.

Stage 0 uses C++23 and the LLVM C++ API. Arena/ID representations and language
behavior are preserved. The compiler exports `--check`, `--emit-llvm`,
`--emit-object`, `--emit-executable`, and `--explain-memory`. Executable generation
is the default; omitting `-o` uses the source path without its extension, placing
the executable beside the source (for example, `examples/main.tp` becomes
`examples/main`). Object
emission targets the build host. ELF linking calls LLD inside `taipanc`, using
the host C runtime paths discovered when CMake configures the compiler. The
automatic runtime configuration currently supports native Linux x86_64 builds.

The Go Hiss driver lives in `hiss/`. Its commands and limitations are
documented in `hiss/README.md`. Go is optional for the existing CMake compiler
build. Hiss runs separate `taipanc` and LLVM-free `taipan-tools` processes.
The latter links `taipan_frontend` plus the standard-library-only import client,
and provides formatting, semantic lints and versioned JSON test discovery. The frontend exports
these operations through `taipan/tools.hpp`; `Lexer::lex_with_trivia` preserves
comment and whitespace spans without changing the parser's token stream.

`@test` marks no-argument top-level None-returning functions. `assert(bool)`
returns None; its runtime failure reports a source byte offset and exits 1.
It does not allocate and works under `@no_alloc`. Comparisons without a concrete
operand type use i64 for integer literals, matching the existing literal default.
The compiler's `--test name` selects a marked function for a generated process
entrypoint, without executing the source main or changing ordinary entry behavior.
Hiss currently builds each test separately into a temporary executable, runs it
in its own process, limits concurrent jobs and reports results deterministically.
`Hiss.toml` sets project inputs, build profiles, test timeout and lint policy.
`hiss config` shows effective settings. `hiss explain --summary` interprets the versioned
report from `taipanc --explain-memory=json`. Package management, configurable formatter
styles and general control-flow dead-store analysis remain future work.
Source module graphs and Python-style imports are described in [modules.md](modules.md).

## enum / match / Optional

`examples/enum.tp` exercises payload variants, unit variants and Optional returns.
`enum Message: Text(value: str)` uses an indented variant declaration in actual
source. Constructors take positional payloads; `match/case` binds payload names
or `_`, supports unit variants and bool literals, and checks exhaustive coverage,
duplicate cases and unreachable cases. Bindings stay local to each arm.

`Optional[T]` accepts T or None without a wrapper constructor. Nested Optional
flattens. Local/parameter `is None` and `is not None` tests refine reads in proven
branches, short-circuit operands and surviving paths after an early return.
Reassignment invalidates facts; loop backedges and joins are conservative.
The matched subject evaluates once. After `case None`, the remaining catch-all
binding projects T. An earlier catch-all binds the whole Optional. None values
can be inferred with auto and printed; `-> None` still denotes a void function.

The existing AST annotations and sole TIR are extended, with no new IR layer.
TIR carries construction, tag reads and payload projections. LLVM currently uses
a tag followed by all variant payload fields in a flat aggregate, zero-initializes
inactive fields, and does not promise a public sum-type ABI or optimized union
layout. Scalar-only sums use the existing register/SSA path. String-bearing sums
use existing carrier slots; cleanup walks only active variant leaves and retains
pointers held by other carriers, borrowed inputs or the return value. Aliased
payload fields are freed once. This adds no GC or RC, and retains the existing
carrier replacement/function-exit release timing and quadratic carrier scans.

Supported payloads include nested structs, enums, Optional, immutable str,
Buffer, Vec, Box and external resources. Recursive layouts require indirection
through [Box](../examples/ownership.tp). Guards, nested/literal integer/string/OR patterns, match expressions,
enum methods/attributes/named constructor arguments
remain unimplemented. Field-path refinement is not implemented.

Tests cover frontend diagnostics and formatting, LLVM/object/embedded ELF runs,
and an ASan/UBSan plus allocation/free audit of nested string sums, Optional
reassignment, borrowed/returned payloads, duplicate string fields and loop/control
flow. The frontend remains independently buildable without LLVM or ICU.

## Generic instantiation and raw pointers

`examples/generics.tp` and `examples/pointers.tp` are runnable examples.
Generic functions, structs, enums and protos use `[T]`/`[T, E]`, optional `T: Proto`
bounds and explicit application `identity[i32](10)` or `Pair[i32](1, 2)`.
Function arguments/expected result types and constructor fields infer arguments;
typed numeric widening is rejected. Methods reuse the owning struct's parameters.
Generic proto conformance is explicit, including `@follows(P[Type])`.

The frontend keeps the original declaration AST through `Ast::generic_source()`.
`GenericContext` clones instances with independent expression/statement IDs and
original source spans; `analyze_source` resolves requests and restarts semantic
annotation until the reachable instance set is concrete. This bootstrap approach
repeats frontend work; it is not incremental compilation. The declaration/type
argument cache reuses instances, and an expanding-instantiation limit diagnoses
unbounded growth. Abstract operations are checked against declared proto contracts;
complete concrete type/memory checks follow for each instance. The initial abstract
checker is conservative, not a full symbolic evaluator. Additional method parameters,
associated types/constants, defaults, variadics and partial specialization
remain unsupported. Callers requiring elaboration use `analyze_source`; the low-level
Semantic API consumes concrete AST declarations.

No HIR or second IR is added. The final AST annotations lower directly into the
existing TIR, with concrete monomorphized functions and types. Generic functions
preserve ordinary binding/alias and effect analysis. Ordinary and generic structs
can contain managed resource fields; see [managed-aggregates.md](managed-aggregates.md).
Mutable resource sum/array/view containers remain restricted. Explicit scalar/pointer `@resource` wrappers are described in
[resources.md](resources.md). Identity on str uses existing
carrier sharing/cleanup, without GC or RC. The frontend retains no LLVM dependency.

`unsafe:` blocks admit `T*`/`T**`, address-of, dereference and indirect assignment.
Only address-taken places receive stack allocas. Ordinary values keep their previous
SSA lowering, and address-taken struct fields use typed GEP. TIR explicitly records
address, load and store operations. Pointer effects propagate through calls and
receiver methods; the pointer analysis conservatively unions origins and rejects
local-address returns and escapes through external indirect stores/calls. Borrowed
pointer returns propagate input origins. It does not prove arbitrary external raw
addresses valid; that remains the unsafe caller's responsibility.

Raw pointer operations and calls exposing raw pointers require unsafe. Addressable storage is
currently limited to concrete value types, with stable function-local storage.
[`core.ptr`, `core.mem` and `alloc`](specification.md#core-alloc) add typed nulls,
element offsets, pointer comparisons, target layout queries, memory moves and
byte fills. The hosted allocator provides automatic `Box[T]` cleanup and
unsafe manual allocation. Plain payloads support safe reads and writes.
Managed payloads are borrowed on read unless a transfer is proved. Replace
the Box to change a managed payload.
The same operators on `T*` retain raw load and store semantics. Managed resource addresses, pointer aggregates,
integer-address conversions and function pointers remain unsupported. User FFI now
has an initial unsafe C/C++ path described in [interop.md](interop.md). `&*p` and indirect
field assignments remain unsupported. Formatting preserves `i32**`, `&x` and `*p`.
The explain report distinguishes addressable stack storage from register values.

## Library boundary

```text
frontend/
  include/taipan/
    frontend.hpp
    syntax/                 lexer/parser, tokens and AST
    semantic/               AST annotations, semantic analysis, types and symbols
    support/                frontend IDs, spans and diagnostics
  src/                      frontend facade and syntax/semantic implementations
  tests/                    LLVM-free tests and independent consumer
compiler/src/
  main.cpp                  CLI, source/output I/O and diagnostic presentation
  driver/                   compiler pipeline, ELF setup and LLD integration
tir/
  include/ir/                TIR and Value/Place/Block IDs
  src/                      AST/SemanticModel to TIR lowering and CFG traversal
libmemprove/
  include/analysis/          MemoryPlan, analysis and certificate interface
  src/analysis/              memory inference, planning and certificate adapter
  proof/                    functional Lean models and build-time proofs
backend/src/backend/llvm/   LLVM lowering and object emission
```

`taipan_frontend` (alias `taipan::frontend`) exposes only its public include
directory and the C++23 requirement. It depends on the C++ standard library;
it does not include or link compiler internals, LLVM or LLD. `taipan_tir`
links the frontend and provides the shared IR. `memprove` produces
`libmemprove.a` and is independently buildable without LLVM/LLD. `taipan_backend`
consumes TIR and MemoryPlan, linking LLVM privately. `taipan_core` is now the
driver/linker target; `taipanc` links it. The driver API returns a project-owned
`LinkResult`; LLD types stay inside the driver. See [libmemprove.md](libmemprove.md)
for what the Lean initialization theorem proves and what remains trusted.

An editor/LSP consumer can use the individual Lexer, Parser and Semantic APIs,
or use the shared entry point:

```cpp
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

auto result = taipan::analyze_source(source);
// result.ast and result.semantics own their data after source is destroyed.
```

`source` must remain valid during analysis. Diagnostics still throw
`DiagnosticError` with the original phase, byte span and message. The frontend
does not run TIR lowering, memory analysis or code generation. The compiler's
`--check` and `--explain-memory` modes retain their existing downstream validation;
LSP analysis uses the frontend API directly. This refactor does not implement an
LSP server or incremental/error-recovering analysis.

`SemanticModel` stores resolved types and local/function bindings keyed by AST
IDs, plus variable and function metadata. Syntax, expression operands and function
bodies stay in the AST; there is no separate HIR node graph. `lower_tir(ast,
semantics)` lives in the shared TIR library and builds the executable representation.
Function identities remain source-order `AstFunctionId` values for calls and
effect propagation.

Supported source constructs are explicitly typed free functions and struct methods, parameters,
typed local declarations, reassignment of existing locals or parameters,
returns, direct function calls, integer/float/string literals,
boolean literals, parentheses, arithmetic `+ - *` (and `/` for floats), comparisons `< > == != <= >=`, and
logical `and`, `or`, `not`. Logical operands and results must be `bool`.
Precedence from low to high is `or`, `and`, `not`, comparisons, bitwise |, ^, &,
shifts, addition, multiplication/division/modulo, unary -/~, and calls/primary expressions. `and` and `or` evaluate left to
right and evaluate the right operand only when needed. Both operands are still
type/name checked, including operands that are skipped at runtime.
Conditional statements support `if`, any number of `elif` branches, an optional
final `else`, nested indented
bodies, early returns, and fallthrough joins. Conditions must be `bool`; there
is no implicit truthiness conversion. Branch-local declarations do not escape
their body. Redeclaring an already visible local or parameter remains an error;
sibling branches may declare the same name with distinct symbol IDs. Non-void
functions must return on every structural path, and statements after an
unconditional return or two returning branches are rejected as unreachable.
Calls can also be standalone expression statements with their scalar result unused.
`while condition:` supports nested indented bodies. Conditions must be `bool` and
are evaluated before every iteration, including the initial zero-iteration check.
Body-local declarations do not escape the body and initialize a new logical
binding on each iteration. Outer bindings and parameters can be reassigned.
Returning from the body exits the function. Return coverage remains conservative:
a loop alone does not prove a non-None function returns, even with a literal True
condition. Both `while` and `for` accept an optional `else` body, executed on
normal exhaustion (including zero iterations), and skipped by `break` or return.
`break` exits the innermost loop body; `continue` retests a while condition or
advances a range before retesting. Control transfer makes subsequent statements
unreachable. An inner loop's `else` belongs to the surrounding scope: its break
or continue targets an enclosing loop body, if one exists.

`for name in range(...):` supports one, two or three integer arguments, with an
exclusive stop, default start 0 and default step 1. Arguments evaluate once,
left to right, before iteration. Their concrete integer type must agree;
literal-only arguments default to i64. Negative steps require a signed type.
A new loop variable is body-local under existing block scope rules. An existing
local or parameter can be the target if its type agrees; an empty range preserves
its previous value. Rebinding the target inside the body does not change the
internal iterator. Range is currently an intrinsic for iterable, not a first-class
stored value or a general collection protocol.

Zero steps are diagnosed for literal arithmetic and provably immutable scalar
initializers whose value can be evaluated. Other steps are checked at runtime
before even an empty range starts. The Linux runtime writes an error to stderr
and terminates with status 1 via `_Exit`; it does not flush pending stdout buffers.
This check introduces no allocation or RC and is allowed in `@no_alloc` functions.
Advancement checks integer bounds before adding the step, so overflow ends the
range normally instead of wrapping back into the loop. Explicit arithmetic in
the loop body follows the checked integer policy below.
Negative literals, general numeric negation and logical `not` are supported.
Scalar numeric types include all eight fixed-width integers, f32/f64 and bool.

Names are resolved to symbol/function IDs. Function signatures are collected
before bodies, allowing forward calls and recursion. Integer literals use the
surrounding type context and are range checked. Mixed numeric types are rejected
without implicit widening. Literal-only comparisons require a concrete operand
type context, defaulting to i64 for integers. Chained comparisons are rejected.

Attributes are parsed generically. Semantic analysis implements argument-free
`@inline` and `@no_alloc`; unknown attributes and unsupported arguments are
rejected. `@inline` reaches LLVM as a hint. `@no_alloc` is checked against the
function effect summary by the memory planner.

TIR has blocks, instructions, terminators, and distinct Place/Value IDs.
Conditionals lower to `TirBranch`; surviving branch exits jump to a merge with
`TirJump`. If both sides return, there is no merge block. A shared CFG query
checks block IDs, targets, reachability and the predecessor-free entry, and
derives predecessors, successors and traversal order. Acyclic CFGs retain
topological order; cyclic CFGs use reverse postorder. These are facts about TIR,
not a second IR. Block storage order need not be execution order.
`while` lowers to a condition header, body and exit, with a backedge from the
surviving body exit to the header. A returning body has no backedge. Conditions
containing logical operators can span several blocks inside the header path.
Range lowers directly into TIR integer values, a hidden counter place, direction
tests and checked advancement blocks. Continue targets advancement; break targets
an exit that bypasses the exhaustion body. Exit and advancement blocks are created
only when referenced, including for bodies that always return or transfer control.

`elif` is represented by an `AstIfStmt` in the previous branch's `no` body,
retaining the `elif` source span. Logical short-circuiting uses existing TIR
branches and a temporary bool place initialized on both paths. The LLVM backend
merges this place through a register PHI; no heap allocation or RC is introduced.
`not` lowers to bool equality with `False`. The frontend remains LLVM-free.
Conditional call effects remain conservative for `@no_alloc` checking.

Scalar bindings are immutable unless an assignment after initialization is
present. The frontend resolves `name = expression` to an existing symbol and
checks its type; untyped initialization and implicit numeric conversions are
not added. TIR reuses `TirAssign` for initialization and reassignment, with source
spans retained for diagnostics. Memory analysis infers binding mutability before
backend emission; the frontend library does not depend on this core analysis.

Direct-name initialization such as `b: i32 = a` connects the bindings in an
initial-value group, including transitive initialization through other names.
This group records initialization history only; it is not a physical alias set
or an exclusive write permission. Multiple bindings in the same group may be
inferred mutable and independently rebound, including in different conditional
arms. Repeated writes to the same binding are allowed; parameters participate
in the same inference. Independently
initialized bindings are separate even if their literal values compare equal.
Ordinary reassignment does not add an initial-value group edge.

Each saved binding retains its value at initialization: after `b: i32 = a` and
`a = 2`, b still denotes the earlier value. Sharing is of the logical value,
not a live pointer to a variable's storage. The scalar LLVM backend reuses the
same SSA definition for the initial bindings, then updates only the reassigned
place's definition. No scalar memory-copy call or hidden runtime bookkeeping is
needed. Memory reports show immutable/mutable status and initial-value group IDs.
Rebinding one scalar place cannot overwrite another place's saved logical value.
The former whole-function restriction to one mutable binding per initialization
group has been removed. Type, initialization, dominance and placement proofs
remain enforced. Scalar-only Copy structs follow the same saved-value rule,
including field updates and inferred receiver mutation. Buffer uses the separate
Non-Copy rules below. Other non-Copy places and unproven escapes remain rejected.

For supported scalar Copy values, physical alias sets are empty and storage cannot escape
by reference. Analysis intersects predecessor initialization states at joins
and rejects reads not initialized on every incoming path. Value definitions
must dominate their uses. Block liveness is computed backwards, with successor
live sets unioned at branches. Definite initialization and value-definition
dominance start from the entry boundary and converge by predecessor intersection;
backward liveness converges by successor union. This handles loop backedges without
treating a value initialized only in the body as initialized before the first
iteration. The legacy `last_read` number is a CFG traversal
position for diagnostics, not a proof of object destruction time across paths.
Analysis also constructs direct-call effect summaries. Allocation/suspension/spawn flags are propagated to
a fixed point. Scalar operations have false flags; print carries a conservative
runtime allocation effect. The planner selects
register placement. The LLVM backend receives `Tir` and its `MemoryPlan` directly;
the plan includes each block's definite initialization input facts.
For register places, it tracks outgoing LLVM values separately per block:
assignments update this mapping and reads capture the current definition.
Parameters start with their LLVM argument values. At joins, identical incoming
definitions are reused and differing definitely initialized values merge through
an LLVM PHI. For loop backedges whose outgoing values are not emitted yet, PHIs
are created first and populated after all blocks are emitted. Trivial PHIs with
one distinct non-self incoming value are removed. A place missing on any incoming
path remains uninitialized. This
emits no stack loads/stores and needs no separate SSA
arena or lowering pass. The backend rejects incompatible plan shapes, unsupported
placements/CFGs, and missing definitions. Memory inference remains in analysis
and planning, before LLVM lowering.
LLVM verifies every generated module. No GC, hidden RC, heap fallback, or implicit
unsafe/FFI call is introduced.

`print(value)` and `Print(value)` resolve to `BuiltinId::Print` when no user
function of that name exists. Local bindings retain their usual precedence;
calling a scalar local is rejected. A print call takes exactly one `i32`, `i64`,
`u32`, `f32`, `f64`, `bool`, `str`, or string literal argument and has no return value. Its internal type is `Void`;
using the call as an initializer, return value or another print argument is
rejected. User functions can declare `-> None`, mapped to the same internal `Void`
type. They accept bare `return` and implicitly return at the end of each open
control-flow path; returning any expression is rejected. `None` is restricted to
return annotations, not local or parameter types, and is not a value literal.
Other return types still require a value on every path. AST and TIR returns carry
an optional value; the backend emits LLVM `void` functions and `ret void`.
The source entry point must be an argument-free `main() -> None`.
The LLVM backend gives the source function an internal `.taipan.main` symbol and
generates an external `i32 main()` that calls it and returns zero on normal
completion, including bare early returns. Source calls to `main()` still call
the None-returning source body. This adapter is included in LLVM IR and object
output as well as embedded ELF builds. The frontend rejects every non-None
return type on `main`, including `i32`, and rejects parameters on main.
Ordinary functions can still return scalar values. Return annotations remain
explicit; top-level executable
statements have not been added.
An integer argument
without a known type uses an `i64` context for this builtin only. Booleans print
as `True` or `False`; each call adds a newline. String literals use double quotes
and support `\0`, `\"`, `\\`, `\n`, `\r`, and `\t` escapes. The lexer preserves
the raw token and byte span; the parser decodes its contents once. Unterminated
literals and unsupported escapes produce diagnostics. Apostrophes, `#`, and `%`
inside a literal are ordinary content. General `str` values are described below;
interpolation and additional literal syntax remain unsupported.

The frontend records builtin identity separately from user function IDs; the
core lowers it to `TirBuiltinCall`. All supported types call one C runtime function:
`__taipan_print(uint32_t kind, uint64_t scalar, const char *data, size_t len)`.
Its private ABI uses tags shared by the compiler and runtime header. Signed `i32`
values are sign extended; `u32` and `bool` values are zero extended. Strings use
an LLVM `{ptr, target-sized length}` constant referring to global literal bytes.
Their length is the decoded byte count, excluding the optional final terminator
and including any embedded NUL. The runtime uses `fwrite` for exactly that length;
NUL never truncates output. There is no string-specific exported print function
or varargs boundary. Managed `str` values pass their data and byte count through
the same print ABI. Float tags carry double bits in the scalar argument; f32 is
extended first. The runtime prints f32 with nine and f64 with seventeen significant digits.
Existing LLVM/object artifacts using the older runtime signature must be recompiled
when switching runtime archives. `taipanc` depends on the runtime archive and passes it to the embedded
linker. Consumers linking emitted LLVM/object output themselves must also link
`build/runtime/libtaipan_runtime.a`. The frontend library has no runtime dependency.
The shim uses libc stdio, which may allocate internally, so print's allocation
effect is conservative and propagates through ordinary calls. `@no_alloc` rejects
functions that reach print. Memory reports distinguish this from allocation-free
scalar code; no GC, hidden RC or user-accessible safe FFI is added.

## Structs and proto contracts

Nominal declarations use the specification's `struct Name:` and `proto Name:`
indented forms. A struct declares typed fields without initializers and methods
with normal function bodies. The first parameter `self` can omit its type in a
member declaration; its type is the owning struct. `Self` in method signatures
also resolves to that struct. A member without a self parameter is an associated
function, called as `Name.function(...)`; instance methods require `value.method(...)`.
Method/function IDs remain in the existing function arena, with an optional struct
owner. Structs and protos have separate declaration arenas and source spans.

Fields may be supported integers, f32, f64, bool, managed str/Buffer/native resources,
or nested structs containing these values. Forward type references are resolved before bodies. Direct or
indirect recursive value layouts, None fields, duplicate type/member names and
unknown types are diagnosed. Distinct struct names remain distinct nominal types
even when they have identical fields. Ordinary structs containing raw pointers
or borrowed views remain restricted; explicit `@resource`
wrappers provide the controlled native-pointer exception in [resources.md](resources.md).

`Point(1, 2)` initializes fields in declaration order. `Point(x=1, y=2)` initializes
named fields; positional arguments may precede named arguments. Every field must
be supplied exactly once, with an exact matching type. Arguments evaluate once in
source order, including reordered named arguments. Field reading uses `value.field`.
Field assignment uses `point.x = value`, including nested paths such as
`box.point.x = value`. The root must be a local or parameter; assigning into a
temporary is diagnosed. The right side evaluates before the current root is
updated, preserving other updates caused by that evaluation. Whole-binding
reassignment remains available: `point = Point(...)`.
Scalar-only struct assignments preserve independent logical snapshots, following
the existing scalar rule. A saved binding keeps its earlier value after either
field updates or method calls on the original binding.

Methods may update fields rooted at `self`, or replace `self` altogether.
The frontend infers the receiver mutation effect through direct writes and
transitive method calls to a fixed point, including recursion and forward calls.
It exposes `mutates_receiver`, inferred InOut receiver access, field targets and
call writeback targets without depending on LLVM. A changing method requires a
local/parameter receiver or a field path rooted at one. A read-only method can
still be called on a temporary. Ordinary non-receiver parameters remain Copy
values: changing such a parameter does not change the caller's binding.

Receiver values evaluate before explicit arguments, which evaluate in source
order. Changing calls write back before their source result is used, including
in conditions, returns and range bounds. Argument expressions that also change
an overlapping receiver path are diagnosed to prevent lost updates; disjoint
paths such as `pair.left.add(pair.right.advance())` remain permitted. Branches,
short-circuit operations, loops, early returns and implicit None returns retain
their existing control flow. Proto signatures still validate types and receiver
kind; property/access requirement syntax is not introduced by effect inference.
These are Copy aggregate semantics, not non-Copy borrowing or ownership inference.

Proto bodies initially contain method/associated-function signatures with explicit
return types, no colon or body. `@follows(P)` on a struct requires each named member
to match the parameter and return types and receiver kind. `Self` in a requirement
is substituted with the implementing struct type. Parameter names need not match.
Attribute arguments use parentheses; the old `@follows[P]` form is rejected.
Multiple declarations or `@follows(P, Q)` can express multiple contracts. Extra
members are allowed. Missing/mismatched members and duplicate conformance entries
produce frontend diagnostics at the declaration or attribute span. Proto names
are not concrete value types and cannot be instantiated. Conformance records are
separate semantic relations; no inheritance, copied implementations or vtables
are introduced. Property requirements remain planned, with storage layout left
to the implementing struct and access permissions checked when used.

Construction and field reading lower directly to TIR `TirConstruct` and `TirField`.
Field writes use `TirUpdateField` followed by the existing `TirAssign` on the root
place. Changing method returns carry the final receiver alongside the optional
source return value; calls expose it through `TirReceiver` and assign it back to
the caller's root. Nested writeback rebuilds only the selected field path using
the current root, preserving disjoint changes. Methods remain qualified functions
and direct calls in the same TIR. LLVM uses named aggregate types,
insertvalue/extractvalue, aggregate PHIs and an internal aggregate result for
changing methods. Memory planning
accepts only proven scalar-only Copy aggregate places, without GC, hidden RC or
heap fallback. At the LLVM IR level no alloca/load/store/memcpy is required for
these logical snapshots; machine register allocation can still spill values.
The aggregate calling convention is internal and does not promise C struct FFI.
The frontend has no LLVM or runtime dependency.

## Initial Non-Copy Buffer path

`Buffer` owns a zero-initialized byte payload and is not a Copy type. Supported
operations are `Buffer(size)` with an i64 size, `read(index) -> u32`,
`write(index, value) -> None`, and `length() -> i64`. Indices are i64 and values
are u32 bytes in 0..255; no implicit numeric conversions or named arguments are
added for these builtins. Sizes must be nonnegative. Negative size literals and
out-of-range byte literals are diagnosed; dynamic sizes, indices and byte values
are checked by the runtime. Failure writes to stderr using a non-allocating
system write and terminates with status 1; pending stdout is not flushed.

```python
data: Buffer = Buffer(4)
data.write(0, 42)
saved: Buffer = data
data = Buffer(2)
data.write(0, 7)
print(saved.read(0))
print(data.read(0))
```

This prints 42 and 7. Direct-name assignment creates a read reference to the
earlier object without copying bytes or invalidating the source. Changing a
read-reference binding's object is diagnosed. The binding may instead be
reassigned to a fresh Buffer, becoming a separate writable object. An owner
may change its object after the last read of other references. If a reference
still has a future read on an incoming CFG path, conflicting mutation is
diagnosed. Live TIR values as well as places participate, so argument evaluation
cannot silently bypass access checks. Different objects remain independent.

Buffer function parameters borrow their payloads. Frontend analysis infers Let
or InOut access through direct writes and calls to a fixed point, including
forward calls and recursion. Passing the same object to simultaneous read and
write parameters is diagnosed; passing read references to changing parameters
is also diagnosed. Rebinding a parameter stays local to that function. A Buffer
return transfers a locally owned resource to the caller, including a local
read reference to that resource. Returning a borrowed managed input now uses
inferred parameter/field dependencies. Structs can hold resource fields, and
methods can return shared managed values; see [managed-aggregates.md](managed-aggregates.md).

The existing TIR carries these operations as builtin calls and ordinary reads,
assignments and returns. A separate analysis implementation in `analysis/buffer.cpp`
computes resource origins, carrier alias relations, read-reference permissions
and instruction-level place/value liveness over the same CFG. A new owned value
clears that carrier's prior alias relations, so fresh allocations remain separate
from previous iterations' saved objects. Relations are conservatively unioned at
joins and backedges; unresolved path correlations can still cause diagnostics.
This increment does not prove arbitrary non-Copy programs or borrowed escapes.

Memory planning selects owned heap payloads for Buffer. A handle contains only
data and length. The backend keeps statically known handle carriers and active
flags in stack slots. Before replacing a carrier, generated pointer comparisons
check whether another active carrier still retains the same payload. A payload
is freed when its final local carrier is discarded. All carriers are discarded
on normal or early function exit; borrowed inputs and the transferred return
payload are excluded from release. Loop-carried slots are reused across iterations.
Slots are finite per compiled function; no runtime object list, graph traversal,
reference counter, hidden RC, GC or copy-on-write is used.

Physical retention can outlast the logical last read, because this first cleanup
plan discards carriers on replacement and function exit. It is not earliest-drop
or stack/region placement inference. `--explain-memory` reports Non-Copy payload
placement, reference sources and this cleanup policy. Existing Copy-only register
lowering remains unchanged. User destructor syntax is not introduced.

Buffer creation has an allocation effect, propagated through ordinary calls.
`@no_alloc` rejects creation; read/write/length access to an existing Buffer is
allowed, including checked error paths. The runtime ABI is compiler-private and
does not expose safe source-level FFI or raw pointers. The frontend library still
needs neither LLVM nor the runtime; ownership/lifetime checks run in the compiler
core after lowering.

## Local type inference

Initialized local declarations support `name: auto = expression`. The lexer
reserves `auto`; the AST retains its source spelling and span, while the semantic
model records the concrete initializer type. No Auto runtime type or TIR node is
introduced. Names, fields, constructors, and function/method results retain their
known type. Context-free integer arithmetic defaults to i64, consistent with
print/range literal defaults. Reassignment and later return/argument contexts do
not change an already inferred local type. Parameters, return types, and struct
fields still require explicit concrete types. Void initializers are diagnosed.
String literals infer str and context-free float literals/arithmetic infer f64.
Existing alias, access, allocation-effect,
and cleanup analysis operates on the same concrete types as explicit declarations.

## Unicode strings and floating values

`str` locals, parameters and returns support immutable UTF-8 scalar strings.
The frontend validates UTF-8 without ICU or LLVM. `len`, indexing, slicing,
find offsets and strip characters use Unicode code points, not bytes or grapheme
clusters. Indexing accepts negative indices; slicing clamps Python-style bounds
and supports omitted parts and negative steps. Bounds failures and dynamic zero
steps exit with a diagnostic; constant zero steps are rejected before lowering.
NUL is ordinary content, including during search, replacement and printing.

Supported operations are concatenation, repetition on either side with i64,
lexicographic ==/< /> comparisons, len(s), and positional methods:
find(needle[, start[, stop]]), replace(old, new[, count]), strip([chars]),
upper(), lower(). Negative replacement count means all occurrences. ICU root
locale provides full case conversion; default strip includes Unicode whitespace
and U+001C through U+001F. No normalization or locale selection is introduced.
split/join and string iteration remain unsupported. Managed strings can be struct fields.

TIR uses the existing builtin-call nodes. Managed strings lower to
{ptr, i64 byte_length, i1 heap_payload}; literal-only direct printing retains its
older constant representation. Runtime helpers use a private pointer/scalar C ABI.
Assignment and borrowed parameters share an immutable handle. String-producing
operations allocate a new payload, including indexing and unchanged case results.
The existing statically bounded Buffer carrier cleanup also tracks str: replacing
a carrier or leaving a function frees a heap payload only when no other active
carrier, borrowed input or returned result retains it. Static literal payloads
are never freed. Returned borrowed handles remain retained by the caller's
carriers, including through recursion. This is deterministic generated cleanup,
with no object reference counters, garbage collection or copy-on-write fallback.
It does not yet implement release immediately after every final read, and its
pairwise carrier checks can produce quadratic cleanup code in large functions.

The hosted runtime build uses ICU uc/data. Strip/case conversion lives in its
own archive object, so ordinary UTF-8/string construction does not select ICU
just to reach another helper. Embedded ELF linking supplies ICU with as-needed
selection, and --build-inputs conservatively reports its resolved files for Hiss
cache fingerprints. Object/LLVM consumers supply the runtime archive and, when
using Unicode strip/case operations, ICU libraries. The standalone frontend
builds without LLVM. It detects ICU for compile-time Unicode operations. A
build without ICU diagnoses case mapping, default whitespace stripping and
Unicode classification at compile time. UTF-8 validation, indexing, search,
explicit strip sets and `isascii` work in either configuration. See [builtin functions](builtins.md)
for the expanded Python-style numeric, reduction, truth and character calls.

f32/f64 literals accept decimal and exponent forms (including .5, 1., 1e3).
APFloat parses the exact source decimal directly into its contextual type using
round-to-nearest, ties-to-even; unconstrained floats default to f64. Arithmetic,
unary negation and ordered comparisons lower to LLVM floating instructions with
fast-math disabled. NaN, infinity, signed zero and division by zero follow IEEE
754. f32(value)/f64(value) explicitly convert numeric values; typed numeric
variables do not implicitly widen. Integer literals can use a floating context.
NaN is unequal to everything: `!=` is true if either operand is NaN, including
NaN compared to itself. Ordered <, >, <= and >= are false if either operand is
NaN. Bool supports == and !=; ordering remains restricted to numbers and str.
Unsigned comparisons use unsigned LLVM predicates; str comparisons use Unicode
lexicographic order through the existing length-aware runtime comparator.
Comparison results are bool and work with auto inference and logical operators.
Chained comparisons still produce a diagnostic; standalone ! remains invalid
and logical negation uses `not`.

frontend_comparison_pipeline checks complete tokens and spans, type checks,
precedence, formatter idempotence and invalid comparisons. logic_pipeline checks
LLVM predicates on typed parameters. native_comparison_pipeline runs signed and
unsigned boundaries, NaN/infinity/signed-zero comparisons, Unicode/NUL strings
and operand evaluation order through LLVM IR, object and embedded ELF output.

frontend_values_pipeline checks parsing, inference, diagnostics and formatting.
native_values_pipeline exercises LLVM, object and embedded ELF output, IEEE edge
cases and direct f32 decimal rounding. Its allocation wrapper checks 100 calls
containing sharing, rebinding, recursive borrowed returns and loop operations;
ASan, UBSan and LeakSanitizer check the same native scenario.

## Integer widths and checked conversions

All eight fixed-width integers are implemented: i8/u8/i16/u16/i32/u32/i64/u64.
The frontend retains literal spelling until contextual typing, then checks the
signed mathematical value and records its exact bit pattern. Uncontextualized
integers still default to i64; `u64(18446744073709551615)` supplies an explicit
context without losing bits in the parser. Negative literals include their sign
in the range check. AST consumers now read `AstIntegerExpr.text`; resolved integer
literal bits are in `SemanticModel.integer_literals`, and TIR stores uint64 bits.

Integer +, -, *, and nonliteral unary negation are checked in every build, also
inside unsafe code. Known constant overflow is a source diagnostic; dynamic
overflow terminates with a byte offset through a nonallocating runtime guard.
LLVM signed/unsigned overflow intrinsics provide the result and flag without
introducing undefined overflow behavior. Proven valid LLVM constants fold
directly. This replaces the former bootstrap wrapping arithmetic.

`i8(value)` through `u64(value)` are explicit numeric conversions, sharing the
existing f32/f64 call syntax. Integer conversions check mathematical range;
direct integer literals receive the target context, while expressions and typed
values are evaluated in their own type first (`u8(300 - 299)` is 1 and
`u64(~0)` is an out-of-range conversion from i64 -1).
float-to-integer conversions truncate toward zero and reject nonfinite or
out-of-range results. Conversion to a float keeps IEEE rounding and can lose
precision. There is no implicit widening, bool conversion or pointer cast.
Known constant failures are diagnosed before lowering; dynamic checks work in
@no_alloc functions. Static evaluation and runtime helpers share a small C/C++
integer support header; the frontend has no LLVM dependency.

Range arguments retain one common integer type. Unsigned ranges use unsigned
steps; descending ranges use signed types. The generated loop checks whether the
next counter would exceed its type and exhausts before performing that increment.
All integer types print through the existing single C print entrypoint, including
the full u64 range. Clang maps native integer widths/signs and typedefs such as
size_t to the corresponding types; imported constants retain full 64-bit text.
Literal macros are evaluated by Clang to preserve native suffix/sign behavior.

frontend_numbers_pipeline covers contextual limits, conversions, constant
overflow and diagnostics. native_numbers_pipeline runs LLVM/object/embedded ELF,
Clang O0/O3, all-width native ABI calls, generic values, range limits and dynamic
failure cases. The integer sanitizer audit compares checked operations against
independent 128-bit reference arithmetic and float casts against long-double
truncation. The Python differential includes every integer width and u64 ratios.

## Integer division and bitwise operations

Integer `/` returns f64. Its private runtime helper rounds the exact
integer ratio to binary64 using 53 significand bits and an exact remainder,
ties-to-even. It preserves signed zero and avoids first rounding i64 inputs to
double. Unsigned 64-bit ratios also avoid overflowing the normalization and
remainder steps. Float `/` retains its contextual float type and IEEE behavior.
Integer `//` rounds toward negative infinity and `%` has the divisor's sign.
Both retain the operand type; floats do not yet support // or %.
Zero divisors and unrepresentable MIN // -1 are diagnosed for constant expressions
and immutable constant bindings, otherwise terminate with a source byte location.
MIN % -1 returns zero; MIN / -1 is a representable f64 result.

`& | ^ ~ << >>` support every integer width. Binary bitwise operands require the same
concrete type. Shift counts accept any supported integer type, while the result
retains the left type. Negative counts and counts >= the left type's bit width
are checked statically when possible and otherwise by a nonallocating helper
before LLVM shifts. Signed right shift is arithmetic; unsigned right shift is logical.
Left shift discards bits beyond the fixed width and carries no LLVM overflow flags.
The diagnostic constant checker and the source-level comptime evaluator share
checked integer primitives. It follows the checked arithmetic policy
above; fixed-width bitwise/shift semantics remain distinct from arithmetic overflow.
These operators and helpers are permitted in @no_alloc functions.

The frontend remains LLVM-free. TIR retains binary nodes and adds a unary
bitwise-inversion node; ownership and cleanup rules are unchanged.
frontend_integer_pipeline covers inference, diagnostics, constant errors and
formatter idempotence. native_integer_pipeline covers LLVM/object/ELF routes,
operand order, dynamic failures and 100,000 sanitizer-audited runtime input pairs.
tests/integer-differential.py additionally compares a shared build of
runtime/src/integer.c against Python, including exact binary64 division bits.

## Boundaries and remaining work

- Associated types/constants, default proto implementations,
  proto refinement, dynamic dispatch and property requirements are not implemented.
  Generic substitution is implemented through frontend instance elaboration.
- [Compile-time evaluation](../examples/comptime.tp) supports immutable module
  and local bindings, scoped blocks, ordinary function calls and recursion.
  The frontend folds checked integers, IEEE f32/f64 values, booleans, characters,
  UTF-8 strings, fixed arrays and closed structs before runtime lowering.
  [String and numeric conversions](../examples/comptime-values.tp) share
  parsing rules with ordinary constant checking. Stored floats round-trip through
  typed literals. Strings retain embedded NUL bytes. Calls can use associated
  functions, instance methods and inferred or explicit generic arguments.
  Receiver writes are applied to the caller's local field path after the call.
  Folded generic calls retain their concrete bounds for the usual conformance
  checks even if no runtime specialization is needed. Generic bodies are
  prepared after substitution.
- [Enum and string evaluation](../examples/comptime-match.tp) stores the active
  tag and payload of a concrete enum, Optional or Result. Match evaluates its
  subject once, validates every pattern and executes one scoped arm. A failed
  `try` propagates to the enclosing evaluated Result function. String splitting
  produces a bounded `Vec[str]` suitable for slicing and joining.
- [Typed and nested vectors](../examples/comptime-vec.tp) use the runtime
  element rules for `Vec[T]`, including plain structs, arrays and other vectors.
  Indexed writes update stored rows. Reading a whole row as a value, inserting
  it or replacing a row preserves independent snapshots. Slices and nested
  iteration borrow the outer vector. Only local, unborrowed owners permit
  in-place updates. A later use of a stale alias or slice is diagnosed.
  `sum`, `min`, `max`, `any` and `all` accept typed vectors and slices.
  Each runtime read of a folded vector reconstructs its elements through
  ordinary Vec creation, append and cleanup.
- [Buffer and Box evaluation](../examples/comptime-storage.tp) uses byte strings
  and typed payloads with compiler-local identities. Folded Buffer reads initialize
  independent storage from length-checked raw bytes. Only boxes without managed children
  can be vector elements. Vectors copy either payload on insertion, replacement and indexed
  reads, including slice reads. Pop transfers ownership. Indexed writes update
  the element by copying, modifying and storing it back. Storage used only by
  the evaluator needs no runtime allocation. Unsafe operations, FFI, external
  resources and side effects remain excluded.
  Expression depth and evaluation work are bounded. See section 9 of the
  [specification](specification.md) for details.
- Semantic annotations include lifetime dependency metadata and an `Inferred` access mode.
  Buffer now has an initial Non-Copy ownership, access and cleanup proof. General
  resource sum/array/view containers, general borrowed view lifetime solving,
  regions and recursive layout remain unimplemented. Source call-site let/inout/sink
  syntax remains unresolved.
- C/C++ header imports and manual `@extern("C")` scalar/pointer declarations
  use an explicit unsafe boundary and conservative effects. Native aggregate
  ABI and arbitrary C++ APIs remain unimplemented. Explicit resource wrappers,
  automatic release and external pointer contracts are described in
  [resources.md](resources.md); see [interop.md](interop.md) for ABI/build limits.
- [Executor/Task calls](executors.md) in `std.concurrent` support ordinary named
  functions with scalar/None results. Arguments support scalars and scoped
  read sharing of Buffer, Vec, str and nested plain structs. Shared local, pool
  and dedicated-thread executors support a single explicit `job.join()` to
  obtain a scalar result, lexical joins for outstanding tasks and RAII shutdown.
  Hosted bookkeeping allocates and pthread support is selected only by
  programs using it. Managed results, async/await state-machine lowering,
  mutable captures, handle escape and cancellation are not implemented. The
  [private executor core](task-executor.md) remains freestanding and allocation-free;
  that does not make the hosted adapter a freestanding source API.
- [`std.sync`](specification.md#sync) provides hosted `Mutex[T]` and `RwLock[T]`
  with scoped read or exclusive access to plain data, Buffer, Vec or Box.
  Creation and exclusive replacement move a managed payload on its last use.
  [Guard-local Vec views](../examples/sync-slices.tp) can retain an old version
  across replacement. Task frames retain shared locks through join. The compiler
  rejects escaping views, nested locking and suspension while a guard is active.
- Integer arithmetic is checked in all builds. Fixed-width bitwise operations
  and left shifts retain the specified bit-discard behavior.
- Multiline declarations/expressions, general iterables, stored range values,
  and non-Copy user-defined types are unsupported. Tabs currently advance
  to eight-column stops; final mixed-tab indentation rules remain to be specified.
- The compiler diagnoses unsupported input rather than silently lowering it.

## Reproduce

`frontend_buffer_pipeline` checks Buffer signatures, inferred Let/InOut parameters,
type classification, unsupported operations and source diagnostics without LLVM.
`buffer_pipeline` checks read-reference permissions, preserved logical snapshots,
last-use mutation, CFG join/backedge conflicts, parameter interference, owned and
borrowed returns, allocation effects, malformed TIR and generated releases.
`native_buffer_pipeline` runs LLVM IR + Clang, object + Clang and embedded LLD
ELF routes. It covers snapshots, zero initialization, byte limits, transitive
access, local parameter rebinding, owned return transfer, recursion, branch joins,
loop slot reuse and early exits, plus dynamic bounds failures. An additional
AddressSanitizer/UndefinedBehaviorSanitizer/LeakSanitizer build wraps allocation
and release to check exact resource balance and reject duplicate releases.
LeakSanitizer needs process tracing permission; restricted sandboxes may need
the test run outside the sandbox, without disabling leak checks.
`examples/buffer.tp` prints 42, 7 and 2.

`frontend_struct_pipeline` checks declaration IDs/spans, forward layouts, Self,
constructor mapping, conformance and invalid declarations/contracts. It also runs
when the compiler and LLVM discovery are disabled. The independent frontend
consumer checks struct/proto annotations without linking the compiler.
`struct_pipeline` checks aggregate TIR validation, snapshots, inferred mutability,
transitive method effects and LLVM PHIs without stack/heap copy operations.
`native_struct_pipeline` compiles and executes through LLVM + Clang, object +
Clang and embedded LLD. It checks both constructor forms and evaluation order,
associated functions, nested fields, Self returns, recursive calls,
aggregate branches/loops, scalar limits and the None main entry wrapper.
It also checks direct/nested field updates, inferred transitive receiver mutation,
value and None method returns, whole-self replacement, disjoint argument mutation,
RHS mutation, saved snapshots, short-circuiting, changing loop conditions and
range bounds. Frontend tests diagnose overlapping mutation and temporary writes;
core tests reject invalid field updates and receiver results/returns.
`examples/struct.tp` prints 3 and 7. `examples/mutation.tp` prints 2, 1 and 10.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j 4
ctest --test-dir build --output-on-failure
build/compiler/taipanc examples/main.tp
./examples/main
```

The examples use `main() -> None` and return exit status 0. `native_pipeline` uses a
separate scalar fixture printing 42, with LLVM IR and direct
object emission followed by host Clang linking. On a configured native ELF host
it also checks embedded LLD linking, the default source-derived name in a nested
directory containing spaces, and a custom output path;
every executable must print 42 and return zero. `scalar_pipeline` retains the semantic/IR/memory
path and invalid-program diagnostics. Assertions remain active in Release builds.
Full compiler tests require a host Clang linker.

`binding_pipeline` checks inferred mutability, transitive initial-value groups,
independent rebinding within initialization groups, parameter/local reassignment,
unproven alias/escape placement rejection, source spans,
type failures, and preserved SSA snapshots without memory-copy instructions.
`native_binding_pipeline` runs all three emission/link routes and checks saved
values, reassignment of either or both initialized bindings, both conditional
paths, nested writes, snapshots taken before and after rebinding, fallthrough
and early returns, and all four scalar types. These tests prove scalar behavior;
they do not establish non-Copy object mutation or destruction semantics.

The native print fixture additionally exercises LLVM/object plus Clang/runtime
linking and embedded LLD, checking exact output and exit 0. It covers all four
scalar argument types, signed minima, unsigned maximum, both bool values, both names,
literal arithmetic and a nested user call. It also covers empty and Korean strings,
quotes/apostrophes, comment/format characters, all supported escapes, and interior,
leading and trailing NUL. Output is captured to files and compared as hexadecimal
bytes so CMake string handling cannot mask NUL truncation. Frontend/core tests also cover builtin
resolution, user-function shadowing, argument count, void misuse, runtime symbol
conflicts and transitive `@no_alloc` rejection.

`branch_pipeline` checks source-to-TIR branches, definite initialization, liveness,
definition dominance, malformed CFG diagnostics, and conditional effects.
`native_branch_pipeline` runs both sides of dynamic conditions through emitted
LLVM/object plus Clang and embedded LLD ELF linking. Its fixture covers nesting,
early returns, no-else fallthrough, two-way joins, branch-local declarations and
side effects in conditions. A synthetic TIR fixture exercises a register PHI
with block storage out of execution order; a C harness executes both incoming
values after host linking. `examples/conditions.tp` is a minimal runnable example.

`loop_pipeline` checks a cyclic CFG with shuffled block storage, loop-carried
initialization, converged liveness, dominance failures, mutability, memory-plan
shape and conditional call effects. `native_loop_pipeline` runs LLVM/object plus
Clang and embedded LLD ELF emission. It covers zero iterations, repeated and
nested loops, branch joins, early returns, side effects and short-circuiting in
conditions, all supported scalar types, saved values and per-iteration local
initialization. `examples/while.tp` prints 0 through 4.
`range_pipeline` checks type inference, invalid iterables and steps, loop control
scope, return coverage and register lowering. `native_range_pipeline` checks all
three emission/linking routes with all arities, both directions, dynamic arguments,
evaluation order, saved bounds, rebound targets, nested loop control, loop else,
i32/i64/u32 boundaries and runtime zero-step termination.

Build only the reusable frontend from the repository root:

```sh
cmake -S . -B build-frontend -DTAIPAN_BUILD_COMPILER=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build-frontend -j 4
ctest --test-dir build-frontend --output-on-failure
```

This configuration does not discover LLVM, LLD or Clang. Alternatively, configure
the frontend directory itself with `cmake -S frontend -B build-frontend-standalone`.
It also supports embedding directly in another CMake project:

```cmake
add_subdirectory(path/to/taipan/frontend frontend-build)
target_link_libraries(taipan_fang PRIVATE taipan_frontend)
```

`frontend_pipeline` exercises direct APIs, owned AST/annotation results, source spans,
forward calls, type checking and phase-specific diagnostics. `frontend_consumer`
configures a separate project with LLVM/LLD discovery disabled, builds and runs
a program linked only to the frontend, and checks its build commands for compiler
dependencies. These tests run in both compiler and frontend-only configurations.

Managed struct fields and managed return dependencies are described in
[managed-aggregates.md](managed-aggregates.md). Remaining memory stages include
vectors of borrowed views, more precise path correlations and earlier releases/placement choices.
Property access contracts remain future work; generic instance elaboration is implemented.

## Fixed-length arrays

`Array[T, N]` is implemented through the existing frontend → TIR → LLVM pipeline.
`N` accepts nonnegative compile-time integers in the i64 length range. A direct
`comptime N: i64` parameter can be inferred from an array extent. Derived
extents are checked after inference. Array literals accept trailing
commas and implicit continuation across bracket/parenthesis lines. An explicit
array context supplies the element type (`a: Array[i32, 3] = [1, 2, 3]`), including
empty arrays. Without context, numeric elements default to i64/f64 and empty
arrays require an annotation. Nested arrays, bool, numeric and existing value
struct elements are supported. Fixed arrays of Buffer track individual element
identities. Other managed elements, raw pointers, enums and Optional remain unsupported.

Arrays can be parameters, results, struct fields and generic type arguments.
`len(a)` returns i64. `a[index]` accepts all integer widths; `-1` selects the last
element. Statically provable bounds failures are compile diagnostics; other
failures terminate with exit 1 and a source byte offset before a memory access.
The full unsigned index is checked before normalization, so u64 max cannot
silently become -1. Empty arrays have no valid index.

`a[i] = value`, `a[i][j] = value`, and mixed array/struct paths such as
`holder.values[i].x = value` replace the logical root value. The RHS is evaluated
first, each index once, and outer bounds are checked before the next index.
An index expression that calls an overlapping changing receiver is diagnosed,
matching the existing restriction on overlapping method argument mutations.
`saved = a` retains its old value when a is subsequently changed. Mutability is
still inferred per binding; a saved binding may itself be reassigned separately.
Changing receiver methods can update an array field through `self.values[i]`.
Calling a changing receiver directly through `a[i].method()` and taking `&a[i]`
await more general place projections and are currently diagnosed.

`for item in a` evaluates a once and traverses that saved logical value, including
when the original binding changes in the body. `break`, `continue` and loop `else`
follow the existing range loop rules. Rebinding item does not update the array.

LLVM uses aggregate SSA, extract/insert for static indices, and checked GEPs with
stack materialization for dynamic indices. Materialization slots are allocated
at function entry and reads initialize storage at the aggregate definition; loops
do not allocate a fresh stack slot on each iteration. Constant arrays may use
private constant storage. Dynamic updates can copy a whole aggregate: this is a
correct value-preserving baseline, not a completed zero-copy placement optimizer.
Array storage needs no GC or hidden RC. Buffer elements retain their own heap allocations.
`--explain-memory` identifies arrays and possible stack materialization.

Read-only `Slice[T]` views are described below. Growable lists are not part of
this step.
`frontend_array_pipeline` covers typing, generic shapes, bounds, rejected resource
elements and multiline formatting. `native_array_pipeline` covers ELF/object/LLVM,
O0/O3, snapshot preservation, nested writes, receiver effects, loop control,
evaluation order, a small-stack loop and ASan/UBSan, plus invalid dynamic indices.

## Read-only slices and inferred lifetimes

`Slice[T]` borrows an immutable logical array value. `values[start:stop:step]`
supports omitted bounds, negative bounds, clamped ranges and positive/negative
steps using Python's indexing rules. Step zero is a compile diagnostic when
provable. Bounds and step use i64, matching the existing string slicing context;
step zero that is only known dynamically is
a runtime error with exit 1 and a source byte offset.
`view[index]` accepts every integer width, preserves full u64 checks and supports
negative indices. Provable bounds failures are compile diagnostics; remaining
accesses are checked before the load. `len`, `for`, loop control and `else` work
for views. Slice expressions evaluate their object and bounds once in source order.

The view contains a data pointer, length and element stride. Slicing an existing
Slice only creates another descriptor and shares its backing. When creating a
Slice from an Array SSA value, the backend gives that logical value stable
storage: constants may use private static storage; other values are materialized
in stable stack storage (shared by proven identical versions as described below,
otherwise isolated per construction). Changing/rebinding the original array does not overwrite
this backing, so the view retains its previous contents even after a raw write to
the original array. Stabilization may store/copy the whole aggregate. Sharing more
backing storage and avoiding such copies are future placement optimizations;
unconditional zero-copy array-to-slice conversion is not promised.

Slice elements are read-only, including fields of struct elements. A Slice binding
can itself be rebound. Element types follow the supported Array and Vec element rules.
Struct fields can borrow slices. Return and receiver dependencies refer to the
specific input field, including views forwarded through calls. Direct enum and
Optional slice payloads, arrays and vectors of borrowed views, pointers to slice
descriptors and C ABI slice parameters/results remain unsupported. Direct indexed changing receivers and
element address-taking retain the existing restrictions.

`libmemprove/src/analysis/slice.cpp` extends the existing TIR memory analysis. It
propagates backing origins through assignments, CFG joins, subslices and calls;
return dependencies reach a fixed point across the call graph, including recursive
calls. Returning a view derived from a Slice parameter is allowed and attributed
to the relevant argument(s). Returning a view of a function-local Array value,
including an Array passed by value or a temporary returned by another function,
is rejected. The first implementation performs no automatic heap promotion.
The frontend library handles types/readonly operations; these return/lifetime
checks currently require the compiler core, as do the existing TIR pointer checks.

Backing slots live for the function and are reused at the same construction site
on subsequent loop iterations. Slice liveness is checked before reuse: keeping
an earlier view live across a conflicting overwrite is rejected. Per-iteration
views whose previous users have finished are accepted. This is conservative
around merged paths and versions recreated in loops; proving additional reuse or
allocating escaping versions is deferred. No GC, hidden RC, manual safe-code
lifetime annotations, or additional IR layer was introduced.

`--explain-memory` marks read-only borrowed views and reports zero-based Slice
return parameter dependencies. `examples/slices.tp` prints 20, 99 and 30.
`frontend_slice_pipeline` checks types, generics, bounds, readonly operations,
restricted containers and formatting. `slice_pipeline` checks borrowed return
summaries, local escape rejection, rebinding, joins, loops and no_alloc.
`native_slice_pipeline` checks ELF/object/LLVM output, O0/O3, saved views after
mutation, recursive returns, nested strides, range normalization, runtime errors,
small-stack loops and ASan/UBSan. It compares generated views and extreme i64
normalization cases to Python as an independent oracle.

## Array copy reduction

`libmemprove/src/analysis/array.cpp` computes reaching logical versions for Array
values through local assignments, aliases, parameters and CFG joins. A single
proven version whose definition executes at most once per function invocation
can share one backing across Array-to-Slice conversions and dynamic Array reads.
Shared Slice backings initialize at the TIR definition point; an LLVM PHI forwarded
by an exit-block read must not move that initialization back into the loop.
The result is recorded in the existing memory plan and used by LLVM lowering;
it adds no new IR layer or frontend dependency. Binding mutability does not
prevent sharing: a subsequent reassignment/update denotes another version, so
existing views keep the earlier backing.

Cyclic CFG components identify definitions that may execute again. Those versions
retain the previous isolated per-slice snapshots and liveness check. A stable
version created before a loop, including an unmodified Array parameter version,
can be shared by views created inside the loop. Ambiguous joins do not coalesce
distinct versions. Address-taken Array places produce separate captured reads,
so raw writes cannot silently change an earlier view. No new alias restrictions
or heap/RC fallback are introduced.

Dynamic Array updates already use a scratch slot. When that update executes at
most once, its completed slot becomes the new immutable version backing; taking
a Slice of the result avoids copying it into another slot. Identical LLVM constant
arrays share private read-only storage, including across functions. General
in-place mutation of a still observable old version is not enabled.

The pre-optimization compiler and the new compiler emitted the following static
full-array store counts for the named functions in `tests/native-copy.tp`. These
are unoptimized LLVM IR counts for four-i32 arrays (16 bytes), not whole-program
timing or bandwidth claims:

| Scenario | Previous | Current |
| --- | ---: | ---: |
| `shared`: three views through aliases plus a dynamic Array read | 4 | 1 |
| `parameter`: two views of the same Array argument version | 2 | 1 |
| `updated`: old/new views around a dynamic element replacement | 3 | 2 |
| `branches`: views in separate branches of a shared version | 2 | 1 |

`copy_pipeline` guards these counts and constant storage deduplication.
`native_copy_pipeline` validates ELF/object/LLVM output at O0/O3, ASan/UBSan,
alias snapshots, divergent joins, raw writes and nested/invariant loops. It writes
`build/copy-metrics.json` with the current IR counts. The existing Slice lifetime
tests still reject escaping local views and conflicting per-iteration reuse.
`--explain-memory` reports version-backed view counts, distinct backing groups and
isolated views; one group is initialized at most once during a function invocation.

Initial Array materialization may still store the entire aggregate, dynamic
replacement still copies the old aggregate into update storage, and repeated
versions in loops remain conservative. Direct element-wise construction into
backing storage and liveness-proven in-place updates are future optimizations.

## Unicode char

`char` is a distinct 32-bit Unicode scalar with single-quoted literals, checked
integer/string conversions, comparisons and UTF-8 print output. String indexing
retains its existing `str` result. See [characters.md](characters.md) for semantics,
FFI boundaries and validation coverage.

## Compiler parallelism and ThinLTO

Adaptive local TIR analysis, explicit compiler/linker thread budgets, stage timing
reports and optional ThinLTO are described in [parallel-build.md](parallel-build.md).
Whole-program memory summaries retain ordered fixed points. Large ThinLTO
executable builds use linkable LLVM bitcode partitions; the sole TIR and the
frontend/core directory boundary remain unchanged.

## RAII resource policy

Compiler-inferred RAII preserves existing binding, alias and mutability rules.
The sole TIR records cleanup points between instructions. MemoryPlan validates
and carries them to LLVM lowering. Statement/condition temporaries, lexical block
exits, loop-body exits including break/continue, and normal/early function returns
discard their carriers while retaining outer aliases, borrowed inputs and returned
resources. Independent named bindings are discarded in reverse declaration order.
This extends executable release timing without adding destructor syntax, an IR,
runtime reference counting or frontend LLVM dependencies.

[memory-management.md](memory-management.md) specifies the implemented scope rules
and pending aggregate/context ordering, recoverable errors and cancellation.
`raii_pipeline` validates cleanup plans and malformed metadata. The native RAII
test verifies actual release order, alias lifetime extension, loop/branch exits,
Buffer/string live allocation counts, ELF/ThinLTO and LLVM/object O0/O3 outputs,
and the complete runtime under ASan/UBSan with leak detection.
