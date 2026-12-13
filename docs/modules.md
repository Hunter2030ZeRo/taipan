# Source modules

```python
import geometry
import pkg.geometry as geo
from geometry import Point, identity as same
from geometry import (
    Point,
    identity,
)
```

`geometry` loads `geometry.tp`; `pkg.geometry` loads `pkg/geometry.tp`.
The default host searches the entry source's directory followed by additional
`--module-path DIR` roots in order. `import pkg.geometry` binds a namespace
accessed as `pkg.geometry`; `as geo` binds the module directly as `geo`.
Local module names can shadow source import bindings within their existing
lexical scopes. Foreign header aliases retain their previous no-shadow rule.

Functions, structs, proto declarations and enums can be explicitly imported,
including generic declarations. Imported names and module aliases can be
re-exported through another module. All top-level declarations are eligible for
explicit import; no new visibility keywords were introduced. Modules expose
compile-time namespaces and declarations. Top-level executable statements and
runtime module objects are not implemented.

Each canonical source identity is parsed once per program, so diamond imports
and aliases/symlinks to the same file share nominal types and definitions.
Separate files can define functions/types with the same spelling. Declarations
use a reserved `__taipan_module_` implementation prefix when composing a program.
Declarations and their lexical references are qualified per module before generic and semantic
analysis, with AST IDs remapped into one program. TIR, memory analysis, LLVM
lowering and ELF linking retain their existing boundaries. The entry source's
`main() -> None` is the executable entry point; an imported `main` is an ordinary
module function.

The initial graph is acyclic. Cycles report the import chain. Missing modules,
missing exported names and conflicting bindings are diagnostics. Wildcard
imports, relative imports (`from .geometry ...`), automatic package initializers
and package installation/resolution are deferred. Folder paths currently provide
namespaces for `.tp` files, rather than a package runtime.

## Core and allocation

Import `core`, `core.ptr` or `core.mem` directly, or use `from core import ptr, mem`.
[`core.ptr`](../std/ptr.hpp) provides unsafe typed pointer operations.
[`core.mem`](../std/mem.hpp) provides target layout queries and unsafe memory operations.
These modules require no allocator. [`alloc`](../std/alloc.hpp) uses the hosted allocator.
`from alloc import Box` brings the managed type into scope. An alias such as
`from alloc import Box as Cell` leaves the name `Box` available to user code.
See the [memory contracts](specification.md#core-alloc) and [example](../examples/allocation.tp).

## Standard modules

[`std.concurrent`](../std/concurrent.hpp) exports `Task`, `Executor`, yield and I/O helpers.
[`std.sync`](../std/sync.hpp) exports [`Mutex` and `RwLock`](specification.md#sync) for scoped access to shared values.
[`std.math`](../std/math.hpp) exports [numeric functions and constants](specification.md#math).
[`std.bits`](../std/bits.hpp) provides [fixed-width bit counts, reversals and rotations](specification.md#bits).
[`std.statistics`](../std/statistics.hpp) provides [sequence statistics](specification.md#statistics).
[`std.io`](../std/io.hpp) and [`std.fs`](../std/fs.hpp) provide synchronous UTF-8 streams and file operations.
Use `try` or `match` on their `Result[T, i32]` values to handle host errors. File predicates return `bool`.
[`std.path`](../std/path.hpp) handles POSIX paths without accessing the filesystem.
[`std.random`](../std/random.hpp) provides per-thread, non-cryptographic random numbers.
[`std.time`](../std/time.hpp) provides clocks, `sleep(seconds)` and `sleep_ms(milliseconds)`.
Update older `std.timer` imports to `std.time`.
See the [hosted API](specification.md#hosted) and [example](../examples/stdlib.tp).

The Stage 0 frontend binds these namespaces before searching for source files. Importing them needs no
module search path. Execution requires the corresponding runtime support.

```python
from std.concurrent import Task, Executor
from std.time import monotonic_ns, sleep, sleep_ms
import std.math as math
from std.math import sqrt as root
from std.statistics import mean, median
from std.bits import count_ones, rotate_left
```

Module aliases, qualified imports and renamed members use the same resolution
rules as other source imports. Without an import, these names remain available
for ordinary user declarations. See [task execution and joins](executors.md).

## Build and tools

```sh
build/compiler/taipanc examples/modules/main.tp -o /tmp/module-demo
build/compiler/taipanc app/main.tp --module-path libraries --check
build/hiss/hiss build app/main.tp --module-path libraries
build/hiss/hiss build app/ --module-path libraries --jobs 4
build/hiss/hiss check app/ --module-path libraries
build/hiss/hiss test app/ --module-path libraries
```

`taipanc --build-inputs source.tp` reports transitive `.tp` dependencies as well
as existing native/header inputs. Its version-1 JSON adds `modules` and `entrypoint`
fields. Hiss fingerprints these inputs and resolves them again before reusing a
cached executable. Changing a transitive module or imported header invalidates
the entry program. Source modules are compiled together for each entry; this is
not per-module object caching or parallel compilation inside taipanc.

Directory builds select sources with an entry `main`, and add the requested
directory as a module search root. Library modules are included through imports.
Independent entry programs retain bounded parallel builds. Explicit file builds
retain their existing behavior. Outputs are checked against module inputs,
including symlink/hardlink aliases, so an output path cannot replace an imported
source. Hiss also checks all reported inputs before replacing an output.

`taipan-tools lint/tests` accept `--module-path`. They validate the imported
program, then report lint warnings/test cases belonging to the selected source.
Directory Hiss operations select each canonical source once, avoiding duplicate
dependency tests. `fmt` formats only the selected source and does not load its
dependencies.

C/C++ header imports retain `import c "header.h" as lib` and
`import cpp "header.hpp" as lib`. Headers are resolved relative to the source
module containing the import. Identical explicit C ABI declarations in different
modules reuse one external LLVM declaration when their Taipan types and ABI agree;
incompatible declarations are rejected. Foreign calls still require `unsafe`.
External resource ownership/lifetime contracts are a subsequent stage.

## Frontend API and diagnostics

`analyze_source` accepts `ModuleOptions` with an entry source identity and a
`ModuleResolver` callback. The callback receives the requested module, importing
source identity and import span, and returns a canonical identity plus source
text. Editors can provide unsaved buffers. `file_module_resolver` is an optional
standard-library filesystem host; no LLVM/Clang dependency is added to
`taipan_frontend`. Header resolution remains a separate `ForeignResolver`.

`FrontendResult.sources` owns a source map. AST spans use disjoint ranges within
that map; the entry source keeps offsets starting at zero. `SourceMap::locate`
maps a span to its file/line/column. Compiler/frontend diagnostics carry an
optional `SourceLocation`, including errors in imported files and TIR memory
checks. Existing runtime checks still report byte offsets; imported-source
offsets belong to this program source map.

`frontend_modules_pipeline` checks virtual sources, namespaces, aliases,
re-exports, diamond identities, generic/proto/enum use, scopes, diagnostics and
formatting. The separate frontend consumer also loads a virtual module with LLVM
discovery disabled. `native_modules_pipeline` exercises ELF/object/LLVM output,
O0/O3 and ASan/UBSan, module-local C/C++ imports, shared C ABI declarations,
memory analysis across modules, transitive Hiss caches, entry selection, test
discovery and source overwrite protection.
