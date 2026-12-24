# Initial C/C++ interoperability

The native Linux x86_64 build uses a separate `taipan-interop` executable linked
with libclang. `taipanc`, the frontend tools and Hiss launch it as a child process.
`taipan_frontend` itself has no Clang or LLVM dependency: a host supplies a
`ForeignResolver` to `analyze_source`, `lint_source` or `discover_tests`.
The compiler still lowers annotated AST directly to TIR, then LLVM IR.

```python
import c "stdio.h" as c

@extern("C")
def abs(value: i32) -> i32

def main() -> None:
    unsafe:
        c.puts("Hello from C")
        print(abs(-42))
```

External declarations have no colon or body. Every external call requires
`unsafe:`, including functions without pointer parameters. Import aliases cannot
be shadowed by declarations, parameters or local bindings.

```sh
cmake -S . -B build -G Ninja
cmake --build build
build/compiler/taipanc examples/ffi.tp
examples/ffi
build/hiss/hiss run examples/ffi.tp
build/compiler/taipanc app.tp -I include -D FEATURE=1 -L lib -l example
build/hiss/hiss run app.tp --link-object native.o
```

Header lookup starts beside the source file, then uses `-I` paths and Clang's
system includes. Absolute header paths also work. `-D` supplies preprocessing
definitions. `-L`, `-l` and `--link-object` select native libraries, objects or
archives for executable output. Dynamic library lookup at program startup still
uses the system loader; no rpath or library installation is implied.
Hiss forwards these options for build/run/check/test, and `-I/-D` for lint and
test discovery. Formatting only needs the parser.

The CMake build requires Clang's CMake package/libclang and the Clang executable
alongside LLVM/LLD. The built host tools record their configured importer and
Clang paths. `TAIPAN_INTEROP` and `TAIPAN_CLANG` override those executables; tool
relocation/installation discovery is a future packaging step. Programs without
header imports do not start either tool. A standalone frontend build still
needs none of these dependencies.

## ABI and currently supported declarations

Imported functions support exact native representations corresponding to
`i8/u8/i16/u16/i32/u32/i64/u64`, `f32`, `f64`, `bool`, `None`, and raw pointers. Typedefs are available
as qualified types, for example `api.Value`. Unsupported declarations in a valid
header do not block unrelated calls; using them produces a diagnostic.

Pointer targets with no current Taipan value representation, including C
records, become opaque types. For example, a library can return `api.Handle*`
and accept that handle in its read/destroy functions. Opaque values cannot be
constructed, dereferenced or passed by value. Canonical opaque identities are
shared across aliases/imports. Native struct field access is not implemented.

A string literal can be passed to an imported `const char*` parameter. It becomes
static, NUL-terminated bytes; embedded NUL bytes remain and have normal C string
semantics. A dynamic `str` argument in an `unsafe:` block is copied into a
temporary NUL-terminated UTF-8 string. An embedded NUL in a dynamic argument
causes a runtime error. The compiler frees the temporary immediately after
the call. Only use this conversion if the callee neither retains the pointer
nor returns a view into it. Writable `char*` and conversion of returned C
strings into `str` require explicit handling.

Enum constants and object macros containing an integer literal (optionally
parenthesized/signed and with an integer suffix) become integer literals, using
the surrounding type context or the usual `i64` default. Macro expressions,
function-like macros and external variables need a function adapter.

Clang generates bridge functions which read/write scalar cells through pointers.
Taipan never guesses a native aggregate ABI. The bridges are compiled to LLVM
bitcode and only needed definitions are linked into the Taipan LLVM module.
Consequently `--emit-llvm`, `--emit-object` and embedded ELF output all include
the used bridges. Native libraries containing the called implementations remain
link dependencies. Manual `@extern("C")` calls use the declared scalar/pointer C
ABI directly; the programmer must supply the exact signature.

`import cpp "header.hpp" as lib` supports non-overloaded free functions, including
namespace qualification such as `lib.engine.calculate(10)`. Clang owns name
mangling and the C++ ABI. An escaping C++ exception is caught at the generated
boundary, emits a diagnostic and aborts the process; exceptions cannot unwind
through Taipan. Constructors, member functions, overload selection, templates,
references, STL values, callbacks/function pointers, variadic calls, aggregate
values and integers wider than 64 bits are outside this initial implementation.
Clang determines native C integer width and signedness, including plain char,
short, long and size_t. For example size_t maps to u64 on the verified native
Linux x86_64 host. Constants retain all unsigned 64 bits, and integer literal
macros are evaluated with their actual C suffix/sign semantics.

## Memory and build inputs

Foreign pointer arguments are conservatively considered writable/capturable,
including reachable pointer indirections. Returned pointers may alias pointer
arguments. Existing local-pointer escape checks and mutability inference consume
these summaries. `@no_alloc` on an external declaration is a trusted caller-supplied
contract; otherwise allocation is unknown and propagates to callers.

Explicit `@resource(release_function)` wrappers now connect native ownership to
automatic cleanup, and `@reads`, `@writes`, `@read_write`, `@noescape` external
contracts narrow the conservative pointer summaries. See [resources.md](resources.md)
for safe wrapper usage, inference, cleanup and initial restrictions. Adoption,
native contract correctness, alignment, pointer validity and exact ABI signatures
remain unsafe binding obligations. Unannotated imports retain conservative
effects. No GC or hidden reference-count fallback is introduced.

`taipanc --build-inputs source.tp` includes transitive headers, bridge support
headers, the importer, its loaded libraries, Clang, and explicit native objects
alongside existing compiler/runtime inputs. Hiss hashes these per source, includes
foreign flags in the key, and rescans dependencies before publishing a successful
build. Header additions/deletions and changed definitions therefore invalidate the
next build. `-L/-l` lookup and linker scripts are not fully tracked, so those builds
explicitly bypass reuse; they still run through the parallel build worker pool.
Native object files must be rebuilt by their producer when their own C/C++ sources
change. Hiss does not yet build arbitrary native source dependencies.

## Writing a backend in Taipan

Both examples lower a small instruction list stored in `Vec[Op]`. Run them
from a scratch directory with the checkout and its build directory available.
The commands below assume the shell starts in the repository root.

```sh
root=$PWD
cd "$(mktemp -d)"
"$root/build/compiler/taipanc" "$root/examples/wasm-backend.tp" -o emit-wasm
./emit-wasm
wasmtime run --invoke inc inc.wasm 41
```

[The WebAssembly example](../examples/wasm-backend.tp) encodes a single
function, signed immediates and section lengths directly in Taipan. The
module exports `inc` and the call above returns 42.

[The LLVM example](../examples/llvm-backend.tp) uses LLVM C headers and the
shared LLVM library on Linux x86-64. It creates the function and its basic
block, lowers each operation with an IR builder and writes a relocatable
object using a target machine. Use the matching LLVM installation.

```sh
"$root/build/compiler/taipanc" "$root/examples/llvm-backend.tp" $(llvm-config --link-shared --libs core native) -o emit-native
./emit-native
printf '%s\n' 'extern int inc(int);' 'int main(void) { return inc(41) != 42; }' > check.c
cc check.c inc.o -o check
./check
```

The examples supply their own input. Stage 0 still passes its internal C++
TIR and memory plan to its C++ backend. Reusing those inputs in a Taipan
backend would require an interface for the verified instructions, layouts
and cleanup decisions.
