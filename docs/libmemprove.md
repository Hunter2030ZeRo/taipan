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
is `analyze_memory(Tir)`, `plan_memory(Tir, Analysis)` and
`verify_initialization(Tir, MemoryPlan)` in `analysis/memory.hpp`. The TIR
library is shared with frontends and backends; it does not introduce another IR.
The middle-end depends on frontend type/diagnostic definitions, TIR and the
host threading library; it does not depend on LLVM, LLD or generated-program
runtime libraries. The backend and driver are separate CMake targets.

## First machine-checked obligation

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
language bridge, per-binding event buffers or Lean runtime are required.

This is a proof of **TIR binding initialization**, not of initialization of every
byte in an object. It does not yet prove SSA dominance, pointer validity,
resource liveness, aliasing, array bounds, FFI, Task concurrency, generated
cleanup, or semantic preservation by LLVM. The TIR-to-event adapter, CFG
enumeration, C++ table indexing and scan, Lean rule serialization and backend
are trusted in this initial implementation. Existing C++ analyses and checks
remain active.

The independent permission prototype in `Permissions.lean` models a single
logical storage object as dead, idle, shared-read or exclusive-write. The
machine-checked transition and trace theorems establish that writes and releases
require idle storage, and obtaining another read permission preserves its
logical storage count. The reader count is a symbolic proof fact, not a
generated runtime reference count. This model is a starting point for formal
ownership analysis; it is **not yet connected to resource TIR or the planner**.
Extending it to identity sets, object fields, rebindings, CFG merges, foreign
contracts and tasks is necessary. The storage-count lemma is an abstract cost
property, not a proof of optimal native allocation or zero-copy code generation.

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
When changing initialization rules, regenerate the committed header with:

```sh
cd libmemprove
lean -DwarningAsError=true --run proof/Initialization.lean src/analysis/initialization_rules.hpp
```

## Formal model roadmap

1. Give TIR's memory operations explicit operational semantics and prove a
   sound abstraction for logical value identity and binding changes.
2. Connect the permission model to borrow/alias inference and release
   obligations; compose interprocedural summaries and control-flow joins.
3. Extend the model to regions, storage placement/reuse, mutable aggregate
   fields, resource contracts, and suspension/task boundaries.
4. Check separate allocation/copy-cost claims against the chosen model.
5. Reduce the trusted boundary with verified certificate extraction and
   lowering or translation validation; expand the Hiss explain proof report.

The formal foundations draw on
[region inference](https://doi.org/10.1006/inco.1996.2613),
[Mezzo permissions](https://gallium.inria.fr/~fpottier/publis/pottier-protzenko-mezzo.pdf)
and [RustBelt](https://people.mpi-sws.org/~dreyer/papers/rustbelt/paper.pdf).
They motivate the design rather than certify Taipan by association. No GC,
hidden RC or implicit managed-payload copies are introduced. A formal cost
model must name the resources measured; it cannot promise globally optimal
placement for arbitrary programs.
