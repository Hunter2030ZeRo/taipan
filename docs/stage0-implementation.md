# Stage 0 implementation status

This increment completes the scalar bootstrap path. It does not implement the
whole Draft 0.1 language. The specification remains authoritative and unchanged.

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
  ir/                       TIR and compiler-only Value/Place/Block IDs
  analysis/                 memory analysis and planning
  backend/llvm/             LLVM lowering and object emission
```

`taipan_frontend` (alias `taipan::frontend`) exposes only its public include
directory and the C++23 requirement. It depends on the C++ standard library;
it does not include or link compiler internals, LLVM or LLD. `taipan_core` links
the frontend publicly because its IR API uses frontend types, and links LLVM/LLD
privately. `taipanc` links the core and receives the frontend transitively. The
driver API returns a project-owned `LinkResult`; LLD types stay inside the core.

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
semantics)` lives in the compiler core and builds the executable representation.
Function identities remain source-order `AstFunctionId` values for calls and
effect propagation.

Supported source constructs are explicitly typed free functions, parameters,
typed local declarations, returns, direct function calls, integer literals,
boolean literals, parentheses, arithmetic `+ - *`, and comparisons `< > ==`.
Conditional statements support `if` with an optional `else`, nested indented
bodies, early returns, and fallthrough joins. Conditions must be `bool`; there
is no implicit truthiness conversion. Branch-local declarations do not escape
their body. Redeclaring an already visible local or parameter remains an error;
sibling branches may declare the same name with distinct symbol IDs. Non-void
functions must return on every structural path, and statements after an
unconditional return or two returning branches are rejected as unreachable.
Calls can also be standalone expression statements with their scalar result unused.
Negative integer literals are supported; general unary expressions are not.
Supported concrete types are `i32`, `i64`, `u32`, and `bool`.

Names are resolved to symbol/function IDs. Function signatures are collected
before bodies, allowing forward calls and recursion. Integer literals use the
surrounding type context and are range checked. Mixed numeric types are rejected
without implicit widening. Literal-only comparisons require a concrete operand
type context and are currently rejected. Chained comparisons are rejected.

Attributes are parsed generically. Semantic analysis implements argument-free
`@inline` and `@no_alloc`; unknown attributes and unsupported arguments are
rejected. `@inline` reaches LLVM as a hint. `@no_alloc` is checked against the
function effect summary by the memory planner.

TIR has blocks, instructions, terminators, and distinct Place/Value IDs.
Conditionals lower to `TirBranch`; surviving branch exits jump to a merge with
`TirJump`. If both sides return, there is no merge block. A shared CFG query
checks block IDs, targets, reachability and acyclicity and derives predecessors,
successors and topological order. These are facts about TIR, not a second IR.
Block storage order need not be execution order. Cyclic CFGs remain unsupported
until loops are implemented.

For supported scalar Copy values, alias sets are empty and storage cannot escape
by reference. Analysis intersects predecessor initialization states at joins
and rejects reads not initialized on every incoming path. Value definitions
must dominate their uses. Block liveness is computed backwards, with successor
live sets unioned at branches. The legacy `last_read` number is a CFG traversal
position for diagnostics, not a proof of object destruction time across paths.
Analysis also constructs direct-call effect summaries. Allocation/suspension/spawn flags are propagated to
a fixed point. Scalar operations have false flags; print carries a conservative
runtime allocation effect. The planner selects
register placement. The LLVM backend receives `Tir` and its `MemoryPlan` directly.
For register places, it tracks outgoing LLVM values separately per block:
assignments update this mapping and reads capture the current definition.
Parameters start with their LLVM argument values. At joins, identical incoming
definitions are reused and differing definitely initialized values merge through
an LLVM PHI. A place missing on any incoming path remains uninitialized. This
emits no stack loads/stores and needs no separate SSA
arena or lowering pass. The backend rejects incompatible plan shapes, unsupported
placements/CFGs, and missing definitions. Memory inference remains in analysis
and planning, before LLVM lowering.
LLVM verifies every generated module. No GC, hidden RC, heap fallback, or implicit
unsafe/FFI call is introduced.

`print(value)` and `Print(value)` resolve to `BuiltinId::Print` when no user
function of that name exists. Local bindings retain their usual precedence;
calling a scalar local is rejected. A print call takes exactly one `i32`, `i64`,
`u32`, `bool`, or string literal argument and has no return value. Its internal type is `Void`;
using the call as an initializer, return value or another print argument is
rejected. User functions can declare `-> None`, mapped to the same internal `Void`
type. They accept bare `return` and implicitly return at the end of each open
control-flow path; returning any expression is rejected. `None` is restricted to
return annotations, not local or parameter types, and is not a value literal.
Other return types still require a value on every path. AST and TIR returns carry
an optional value; the backend emits LLVM `void` functions and `ret void`.
An integer argument
without a known type uses an `i64` context for this builtin only. Booleans print
as `True` or `False`; each call adds a newline. String literals use double quotes
and support `\0`, `\"`, `\\`, `\n`, `\r`, and `\t` escapes. The lexer preserves
the raw token and byte span; the parser decodes its contents once. Unterminated
literals and unsupported escapes produce diagnostics. Apostrophes, `#`, and `%`
inside a literal are ordinary content. General source-level string types, string
locals/parameters/returns, concatenation, interpolation, and additional literal
syntax remain unspecified and unsupported.

The frontend records builtin identity separately from user function IDs; the
core lowers it to `TirBuiltinCall`. All supported types call one C runtime function:
`__taipan_print(uint32_t kind, int64_t scalar, const char *data, size_t len)`.
Its private ABI uses tags shared by the compiler and runtime header. Signed `i32`
values are sign extended; `u32` and `bool` values are zero extended. Strings use
an LLVM `{ptr, target-sized length}` constant referring to global literal bytes.
Their length is the decoded byte count, excluding the optional final terminator
and including any embedded NUL. The runtime uses `fwrite` for exactly that length;
NUL never truncates output. There is no string-specific exported print function,
varargs boundary, compiler-managed heap allocation, or added ownership bookkeeping.
Existing LLVM/object artifacts using the older runtime signature must be recompiled
when switching runtime archives. `taipanc` depends on the runtime archive and passes it to the embedded
linker. Consumers linking emitted LLVM/object output themselves must also link
`build/runtime/libtaipan_runtime.a`. The frontend library has no runtime dependency.
The shim uses libc stdio, which may allocate internally, so print's allocation
effect is conservative and propagates through ordinary calls. `@no_alloc` rejects
functions that reach print. Memory reports distinguish this from allocation-free
scalar code; no GC, hidden RC or user-accessible safe FFI is added.

## Boundaries and remaining work

- Struct/proto declarations, fields, methods, conformance checking, and generic
  instantiation are not implemented. Symbol categories, proto relation IDs, and
  generic substitution records distinguish these concepts for subsequent work.
  These records are extension slots, not implemented source features.
- Evaluation stage is distinct from symbol kind; actual comptime evaluation is
  not implemented. Its unresolved surface syntax is not accepted.
- Semantic annotations include lifetime dependency metadata and an `Inferred` access mode.
  This increment proves only scalar Copy behavior. It does not implement object
  ownership, borrow inference, return lifetime solving, destruction, regions,
  recursive layout, or heap placement. It does not resolve non-Copy assignment
  or the call-site let/inout/sink syntax.
- FFI declarations/calls and unsafe source boundaries are rejected. No safe
  foreign-call path exists. Implementing FFI will require an explicit unsafe
  semantic boundary and conservative effects.
- Async/task capture and suspension analysis are future compiler boundaries;
  effect slots do not constitute implemented task support. SIMD and threading
  implementations are not added to the compiler.
- Division is rejected before IR lowering until its rounding and failure
  semantics are specified. Other integer operations currently use LLVM
  bit-vector arithmetic without poison-producing overflow flags. Overflow policy
  remains a language decision; wrapping code generation is a bootstrap limitation,
  not a change to the specification.
- Multiline declarations/expressions, `elif`, loops,
  source reassignment, and user-defined types are unsupported. Tabs currently advance
  to eight-column stops; final mixed-tab indentation rules remain to be specified.
- The compiler diagnoses unsupported input rather than silently lowering it.

## Reproduce

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j 4
ctest --test-dir build --output-on-failure
build/compiler/taipanc examples/main.tp
./examples/main
```

The example prints `42` and returns exit status 0. `native_pipeline` retains a
separate scalar fixture returning 42, with LLVM IR and direct
object emission followed by host Clang linking. On a configured native ELF host
it also checks embedded LLD linking, the default source-derived name in a nested
directory containing spaces, and a custom output path;
every executable must return 42. `scalar_pipeline` retains the semantic/IR/memory
path and invalid-program diagnostics. Assertions remain active in Release builds.
Full compiler tests require a host Clang linker.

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
definition dominance, malformed/cyclic CFG diagnostics, and conditional effects.
`native_branch_pipeline` runs both sides of dynamic conditions through emitted
LLVM/object plus Clang and embedded LLD ELF linking. Its fixture covers nesting,
early returns, no-else fallthrough, two-way joins, branch-local declarations and
side effects in conditions. A synthetic TIR fixture exercises a register PHI
with block storage out of execution order; a C harness executes both incoming
values after host linking. `examples/conditions.tp` is a minimal runnable example.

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

The next implementation stage is the declaration arena and nominal struct/proto
resolution, followed by generic substitution and conformance checks. Non-Copy
memory semantics must remain blocked on the explicit unresolved design choices.
