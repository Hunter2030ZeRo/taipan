# taipan
Reliable, efficient and performant softwares made easy.

[Taipan language specification (한국어)](docs/specification.md) covers current
syntax, safety rules, runnable examples and open design decisions.

Start a [Hiss project](hiss/README.md) with `hiss new hello`, or use `hiss init` in an
existing directory. From the project directory, run `hiss run` or `hiss test`.
The Go toolchain also provides `build`, `check`, `fmt` and `lint`. Run `hiss config` to inspect
the selected profile or `hiss explain --summary` to inspect inferred memory decisions.

Use `taipanc --list-targets` to see the targets built into this compiler.
`taipanc --target aarch64-linux-gnu app.tp -o app-arm64` and
`hiss build app.tp --target riscv64-linux-gnu -o app-rv64` produce static
Linux executables with a [limited cross runtime](docs/specification.md#targets).

The compiler can select parallel local TIR analysis for substantial independent
work. Optional ThinLTO adds summary bitcode and bounded parallel backend jobs;
Hiss coordinates the total thread budget. See [parallel build and ThinLTO](docs/parallel-build.md).

The compiler is split into the frontend, shared TIR, `libmemprove` middle-end,
and LLVM backend. The native C++ checker covers binding initialization,
TIR value definitions, managed carriers, Buffer write permissions and bounds, structured
execution lifetimes, Array backing identities, managed field/call summaries,
last-alias release guards, and interprocedural lifetime certificates for
Buffer and native `@resource` fields in ordinary and nested structs.
Lean proofs are checked in proof-enabled builds without linking Lean.
See [libmemprove architecture and proof limits](docs/libmemprove.md).

For tagged enums, exhaustive `match/case` and `Optional[T]` with Python-style
None checks, see [the runnable example](examples/enum.tp) and
[the current implementation scope](docs/stage0-implementation.md).
The [Result example](examples/result.tp) uses `try port(n)` to propagate typed
errors and `match` to handle them. [Python-style lambdas](examples/lambdas.tp)
support direct calls and read-only lexical captures. Saved values survive
rebinding. Conflicting writes through borrowed storage are diagnosed.

User-defined `[T]` generics and unsafe `T*` pointers have runnable examples in
[generics.tp](examples/generics.tp) and [pointers.tp](examples/pointers.tp).

C header imports, `@extern("C")`, and initial C++ function bridges are available.
See [ffi.tp](examples/ffi.tp) and [interop scope and usage](docs/interop.md).

Taipan adopts compiler-inferred RAII as its default memory/resource policy,
while preserving logical-value aliases and automatic mutability inference.
Block exits, loop transfers, statement temporaries and function returns have
generated cleanup that preserves retained aliases and returned resources.
See [the policy and current implementation boundary](docs/memory-management.md).

Managed native handles use `@resource(release_function)` with inferred access and
automatic cleanup. External pointer contracts use `@reads`, `@writes`,
`@read_write` and `@noescape`. See [the C/C++ example](examples/resources/main.tp)
and [resource contracts and current limits](docs/resources.md).

Ordinary and generic structs can contain managed strings, Buffers and native
resources, with inferred field return dependencies and automatic cleanup. See
[managed-structs.tp](examples/managed-structs.tp) and
[managed aggregate semantics](docs/managed-aggregates.md).

Unicode `char` values use single-quoted literals such as `'가'`, checked scalar
conversions and UTF-8 output. See [characters.tp](examples/characters.tp) and
[character semantics](docs/characters.md).

All fixed-width 8/16/32/64-bit integers use checked arithmetic and explicit numeric
conversions. See [numbers.tp](examples/numbers.tp) for u64 limits and conversion examples.

Python-style builtin calls include `abs`, `min`, `max`, `sum`, `all`, `any`,
`bool`, `int`, `float`, `str`, `bin`, `oct`, `hex`, `ord` and `chr`. They use
checked static types and require no Python runtime. See [builtins.tp](examples/builtins.tp) and [supported overloads and
differences from Python](docs/builtins.md). Import [`std.math`](examples/math.tp)
for floating-point functions, checked integer rounding and constants such as
`math.pi`. Use [`std.statistics`](examples/statistics.tp) for the mean, median,
variance and standard deviation of arrays, slices and vectors.
Use [`std.bits`](examples/bits.tp) for integer bit counts, rotations, bit reversal
and byte swapping. These operations work without the hosted runtime.
[Low-level memory](docs/specification.md#core-alloc) uses `core.mem` for target
layout and `core.ptr` for typed pointer operations. The hosted `alloc` module
offers an automatically released `Box[T]` and an unsafe raw allocator.
Use `*box` to read the value and `*box = value` to update it safely.
See [allocation.tp](examples/allocation.tp).
The [hosted modules](docs/specification.md#hosted) cover standard streams (`std.io`),
UTF-8 files (`std.fs`), lexical POSIX paths (`std.path`), pseudorandom numbers
(`std.random`) and clocks (`std.time`). See [stdlib.tp](examples/stdlib.tp).
The [minimal runtime and Task/async
design](docs/runtime-and-tasks.md) separates current support from proposed
freestanding execution. The [private Task executor core](docs/task-executor.md)
is available. Import [`Task` and `Executor`](docs/executors.md) with
`from std.concurrent import Task, Executor`. Use `job.join()` for a scalar
result or let scope exit wait for outstanding work. The local, pool and
dedicated-thread executors can share
Buffer, Vec and str payloads in read-only arguments, including nested plain structs.
For shared updates, import [`Mutex` or `RwLock`](docs/specification.md#sync) from
`std.sync`. A `with` block releases its lock on exit. See [sync.tp](examples/sync.tp)
for plain data and [sync-managed.tp](examples/sync-managed.tp) for Buffer, Vec and Box.
The [local executor](docs/executors.md#cooperative-local-io) switches tasks on
explicit yields, timers and supported descriptor waits on one OS thread.
Import `sleep` or `sleep_ms` from `std.time` with or without an executor. See [local-io.tp](examples/local-io.tp).

`int(text, base=...)` and `float(text)` parse numeric strings with Python-style
signs, whitespace, separators and Unicode decimal digits. Integer parsing stays
within checked `i64`; float text parsing uses the hosted C numeric locale.

[`Vec[T]`](examples/vectors.tp) supports checked indexing, element replacement,
iteration, `append`, `pop`, nested vectors and borrowed `Slice[T]` views.
[Python-style string methods](examples/strings.tp) include `split`, `rsplit`,
`splitlines`, `join` and `rfind`. Taipan's `remove(sub)` is shorthand for
`replace(sub, "")`. `usize` and `isize` are distinct pointer-width
integers on the supported 64-bit targets. `len` still returns `i64`.

Fixed-length `Array[T, N]` values support literals, checked negative indices,
element replacement, `len` and `for`. Saved bindings retain their previous values.
See [arrays.tp](examples/arrays.tp). Read-only `Slice[T]` views support Python-style
slicing and inferred borrowed return dependencies; see [slices.tp](examples/slices.tp).

Python-style source module imports (`import geometry as geo`, `from geometry import Point`)
support functions, structs, protocols and generics. See [the module example](examples/modules/main.tp)
and [module resolution and current limits](docs/modules.md).
