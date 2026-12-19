# Adaptive compiler threads and ThinLTO

The Go Hiss scheduler still launches compiler processes. Each `taipanc` can now
also run independent local TIR analyses concurrently. Whole-program pointer,
Slice, aggregate resource summaries and effect propagation retain their existing
ordered fixed-point algorithms. No extra IR, runtime ownership mechanism or
language syntax is introduced; the pipeline remains frontend → TIR → LLVM → ELF.

## Commands

```sh
taipanc app.tp --threads auto -o app
taipanc app.tp --threads 1 --time-report -o app
taipanc app.tp --lto thin --threads 4 --time-report -o app
hiss build app.tp --lto thin --threads 4
hiss build apps/ --jobs 4 --threads 8
hiss test tests/ --lto thin --threads 4
```

`--threads N` is an upper bound, from 1 through 256. `auto` is the default and
uses at most eight hardware threads. Small inputs remain serial even with a
higher explicit limit. No runtime timing contest is run during compilation.

Local TIR analysis uses a deterministic work estimate: roughly 2,048 TIR values
per worker, at least two substantial independent functions (128 values each),
and sufficient work outside the largest function. Each worker reads immutable
TIR and produces its own function facts. Results and diagnostics are consumed in
original function order. If an additional OS thread cannot be created, existing
workers finish the queue. A single large function does not become several jobs.
These are conservative initial heuristics, not a guarantee that every selected
parallel run is faster. Global analyses and frontend/LLVM lowering remain serial.

Hiss treats `--threads` as a total CPU budget across its active compiler jobs.
Its default is at most eight available Go scheduler CPUs. It limits process
concurrency by both `--jobs` and the budget, then gives each compiler a share.
For example, two jobs under a budget of eight each receive a limit of four.
Build-input discovery and test discovery also respect the process budget. Hiss
passes compiler-only options to `taipanc`, not the LLVM-free frontend tool.
Thread limits bound controlled analysis and linker workers; they do not account
for unrelated application processes or every helper thread in system libraries.

## Incremental executable builds

Run `taipanc app.tp --time-report -o app` twice, then edit one function and
build again. On Linux, ordinary executable builds look up stage results by
default. Native object partitioning still starts at two TIR functions unless
`--incremental` is explicit. The `incremental` status describes this last
step. `--no-incremental` bypasses reads and writes at **every** stage.
Hiss checks its executable and dependency graph first. `hiss build --rebuild`
also requests a full compilation from compilers advertising this option.

The additional JSON counters in `--time-report` count actual reuse.

| Counter | Unit and conditions |
| --- | --- |
| `parse_hits`, `parse_misses` | One parser output per source module, keyed by the full input bytes before relocation. Imports and headers resolve again. |
| `semantic_hits` | One restored function body's expression types, literals, bindings and assignments. Declarations, parameters and attributes are checked first. |
| `tir_hits` | One restored TIR body after checking current parameter access and receiver effects. |
| `local_proof_hits` | One pair of initialization and value-definition checks in the memory planner. The key covers the full TIR function and both incoming fact tables. |
| `ownership_hits`, `ownership_misses` | Functions restored or recomputed in eligible ownership groups. |
| `managed_proof_hits` | Restored managed identity certificates, including interprocedural access and return summaries. |
| `buffer_lifetime_hits` | Restored physical lifetime plans, including certified aggregate fields. |
| `execution_hits` | Functions with restored Task or Executor lifetime states. |
| `pointer_hits`, `slice_hits` | Restored functions with a pointer or Slice parameter, result, place or value, respectively. |
| `lock_hits` | Restored functions that previously required a local lock check. |
| `llvm_ir_hits` | One verified function bitcode fragment rebound to current LLVM declarations before module verification. |

Body reuse currently covers top-level functions with scalar parameters and a
scalar result, local arithmetic, assignments, comparisons, branches, while
loops and direct scalar calls. It uses resolved syntax and the signatures of
called functions. A caller can survive a callee body edit. Relative source,
symbol and AST positions let an unchanged body move after an earlier edit.
TIR locations are restored at the new offsets. Local proof and LLVM keys use current
positions, so an edit moving a checked operation can require new code.

Managed storage, methods and Task operations still use normal semantic and
TIR lowering. Their memory analysis can be reused independently.

### Ownership dependencies

After lowering, libmemprove groups mutually recursive functions into strongly
connected components. It follows direct calls, Task callbacks and implicit
`@resource` releasers. A component's body key covers its TIR, referenced
layouts, call signatures, access modes and foreign contracts. The proof key
also binds each external reference to that function's current memory contract.
Function and type IDs are remapped within the component. Automatic joins use
TIR sites so warnings point to the current source.

The contract includes the following facts.

- Allocation, suspension, Task creation and operations that can interrupt a
  critical section, including indirect lock acquisition.
- Returned, written, freed and indirectly stored pointer paths, including
  dereference depth, and the parameters borrowed by a returned Slice.
- Managed field accesses, writes and return aliases, plus joint physical
  return rows for the result and any changed receiver. Local drop sites,
  block states and the callee's own call list stay private.

An edit triggers inference for the changed component. If its contract stays
the same, callers can reuse their previous proofs. If it changes, propagation
stops at the first unchanged contract on each path. For example, changing
which input pointer a function returns requires rechecking the function that
dereferences it. If that consumer returns an integer and exposes the same
effects, its caller can still hit. Code generation separately tracks changes
to executable behavior.

On a cold build, groups without prior entries can be solved together. For
a previously seen body the compiler waits for pending dependencies before
looking up its proof. The body marker alone never authorizes reuse. A missing
or damaged proof triggers fresh inference. The driver publishes only after
successful planning. Recursive groups share one atomic entry.

The planner still checks resource carriers, execution, array identities and
bounds. The LLVM backend rechecks lock lifetimes and the full set of memory
certificates before code generation. ThinLTO and non-executable outputs bypass
the stage caches.

Run `python3 tests/benchmark-ownership.py build/compiler/taipanc` to time five
edits of a Buffer producer in a 65-function program. Each edit preserves the
contract. The benchmark checks program output and expects 64 ownership hits
and one miss per edit. Use `--baseline PATH` to include an earlier incremental
compiler. Analysis and planning times exclude independent backend checks.

### Native code generation

After verifying the LLVM module, the backend groups definitions by source
module. Each module key covers serialized LLVM bitcode, including target
layout, used declarations,
private data, task callbacks and the selected entry wrapper. A matching module
manifest supplies its ordered function object keys. A module miss triggers
a second lookup for each function. A changed callee body can leave the caller
unchanged. A new ABI, different constant, checked-operation source offset or
different memory plan that changes the emitted IR invalidates affected units.
LLD always links the current set of objects when the compiler runs.

The `--time-report` JSON includes `incremental`, `module_hits`, `module_misses`,
`function_hits`, `function_misses` and `cache_write_errors`. Function hits include
all functions served by module hits. For example, four functions in two modules
can produce one module hit, one module miss, three function hits and one
function miss after an edit. First builds may cost more due to partitioning
and cache writes. ThinLTO, foreign bitcode bridges and unsupported shared
private definitions retain their original code generation paths. Standalone
`--emit-object` writes one object as before.

The private cache lives in `$XDG_CACHE_HOME/taipanc/objects-v1` or
`~/.cache/taipanc/objects-v1` by default. Use a trusted user cache directory
because the files contain executable code. Entries are separated by compiler
file identity, LLVM version and runtime mode. The backend checks each payload
against a checksum bound to its key and replaces files atomically. Missing or
damaged entries trigger regeneration. If a private cache directory cannot
be created, the compiler uses the regular backend. Removing this directory
discards cached code. There is currently no automatic size limit.

To compare full builds with one-function edits across five synthetic modules,
run `python3 tests/benchmark-incremental.py build/compiler/taipanc`. It measures
one cold build and averages five edits, full builds and unchanged builds for
each size. The timer includes process startup and linking. The benchmark
checks the reuse counts and compares program output outside the timed section.
The separate parallelism benchmark disables object reuse for every sample.

## ThinLTO

`--lto thin` / `--lto=thin` enables LLVM ThinLTO. The default `off` retains native
object emission. ThinLTO uses the O2 pre-link pipeline, module summary indexes
and module hashes; embedded LLD performs the final link-time optimization and
native code generation. Fast-math stays disabled and checked integer operations
and runtime lifetime handling retain their existing semantics.

The complete LLVM module is pre-link optimized before partitioning, so C++
linkonce/COMDAT static definitions retain their cross-partition uses. Each
partition then receives its own summary without another pre-link dead-code pass.
For executable builds with enough independent LLVM work, LLVM SplitModule makes
several linkable bitcode partitions. Selection follows the thread limit, roughly
8,192 LLVM instructions per partition, substantial independent functions and
work outside the largest function. Local symbols receive a content-derived
namespace before being externalized, preserving per-module static state across
partitions. Modules containing module-level or function inline assembly keep one
partition because textual assembly references cannot safely be renamed/split.
LLD receives explicit `--threads` and `--thinlto-jobs` limits. A small standalone
program therefore uses one analysis worker and one linker/backend worker.

`--emit-object --lto thin -o app.o` produces one LLVM bitcode object with a summary,
not an ELF relocatable object. This follows Clang's LTO object convention. It can
be linked with compatible Clang/LLD (`-flto=thin -fuse-ld=lld`) or supplied through
`--link-object`. Native objects and compatible bitcode objects can be mixed.
Single-file object output is not partitioned. `--emit-llvm` continues to produce
textual LLVM IR, and `--check` validates the existing pipeline without a link.
C/C++ header bridges are incorporated before ThinLTO preparation. External
bitcode must be compatible with the LLVM version used by the compiler.

This adds no persistent ThinLTO backend cache. Hiss still caches final executable
results; LTO selection and resolved compiler thread limits are included in its
build key.
Parallel LLVM lowering into a shared context is not attempted: LLD owns the
independent backend contexts for the emitted partitions.

## Measurement and verification

`--time-report` prints one `taipanc timings: {...}` JSON record on stderr after a
successful compilation. It contains frontend, TIR, analysis, memory planning,
backend and link milliseconds, plus the thread limit, selected analysis workers,
code generation units and linker worker limit. These counts describe selected
limits/units, not a sampled measurement of peak CPU utilization. On a Hiss cache
hit the compiler is not rebuilt and no new compilation timing is emitted.

```sh
python3 tests/benchmark-compile.py build/compiler/taipanc \
    --threads 4 --repeats 3 --output /tmp/taipan-compile-benchmark.json
```

The benchmark compares small, medium and large synthetic checked-integer
programs, normal/ThinLTO builds and one/four-thread limits. It verifies executable
output and reports wall/stage medians. Run it without other builds or tests to
reduce measurement noise. Results do not establish performance for all projects;
ThinLTO adds optimization work and can increase build time.

A five-run measurement on the current Linux x86_64 / LLVM 23.1.3 host gave the
following wall-time medians (milliseconds). The two values compare thread limits
of one and four, with all other options equal:

| Input | Normal, 1 → 4 | ThinLTO, 1 → 4 | Selected workers / ThinLTO units at limit 4 |
| --- | --- | --- | --- |
| Small: 4 functions × 4 steps | 30.40 → 30.33 | 30.94 → 30.09 | 1 / 1 |
| Medium: 32 functions × 24 steps | 198.34 → 199.90 | 200.09 → 199.19 | 1 / 1 |
| Large: 128 functions × 48 steps | 1508.35 → 1492.83 | 1560.54 → 1480.31 | 4 / 4 |

Large-input analysis time fell from 76.93 to 55.45 ms in the normal build,
roughly 28%; total time fell roughly 1%. ThinLTO total time fell roughly 5%.
Frontend, global analyses and LLVM lowering still contain serial work. Small
wall-time differences are measurement noise, not evidence of parallel speedup.
The 8,192-instruction partition threshold was chosen after a lower threshold
made the medium workload slower. Raw samples are saved as
`build/parallel-benchmark-2026-10-25.json`; rerun the benchmark for other workloads.

`parallel_pipeline` compares serial/parallel memory reports and LLVM IR and checks
small, large and one-dominant-function selection. `native_parallel_pipeline`
checks summaries in actual bitcode, ordinary/ThinLTO ELF equivalence, multiple
partitions, C static state and inline assembly fallback, external bitcode, managed
cleanup under ASan/UBSan, checked overflow, Hiss forwarding/cache invalidation and
test execution. The compiler analysis test can also be built with ThreadSanitizer.
The Go tests exercise bounded job/thread budgets and race detection separately.

LLVM references: [ThinLTO](https://clang.llvm.org/docs/ThinLTO.html) and
[LLVM module splitting](https://llvm.org/doxygen/SplitModule_8h.html).
