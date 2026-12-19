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

Run `taipanc app.tp --time-report -o app` twice, then change a function body
and build again. Linux executable builds with more than one TIR function
automatically use the native object cache. Use `--incremental` to include
single-function programs or `--no-incremental` for a baseline that neither
reads nor populates the object cache. Hiss still checks its executable and
dependency graph first. When the compiler advertises incremental support,
`hiss build --rebuild` also bypasses the compiler's object cache.

Every compiler invocation repeats parsing, type checking, comptime, TIR
construction, whole-program memory analysis, certificate checking and LLVM
lowering. Only the native object emission step is incremental. After verifying
the LLVM module, the backend groups definitions by source module. Each module
key covers serialized LLVM bitcode, including target layout, used declarations,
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
