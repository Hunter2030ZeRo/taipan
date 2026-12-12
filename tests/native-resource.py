"""Check foreign contracts and managed resource cleanup against C and C++ libraries."""
from pathlib import Path
import re
import resource
import subprocess
import sys
import tempfile

compiler, tools, hiss, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="resource space ", dir=work) as temporary:
    directory = Path(temporary)
    example = root / "examples/resources"
    (directory / "native.h").write_bytes((example / "native.h").read_bytes())
    binding = directory / "binding.tp"
    main = directory / "main.tp"
    native_object, binary, ir, obj = [directory / name for name in ("native.o", "program", "module.ll", "module.o")]
    source = '''from binding import NativeBuffer, Readable, create
IMPORT

@no_alloc
def read(value: NativeBuffer) -> i32:
    return value.read()

def generic_read[T: Readable](value: T) -> i32:
    return value.read()

def mutate(value: NativeBuffer) -> None:
    alias: auto = value
    alias.add(1)

@no_alloc
def borrow(value: NativeBuffer) -> NativeBuffer:
    return value

def owned(flag: bool) -> NativeBuffer:
    if flag:
        return create(3)
    value: auto = create(4)
    return value

def choose_native(value: NativeBuffer, keep: bool) -> NativeBuffer:
    if keep:
        return borrow(value)
    return create(83)

def transfer() -> None:
    for index in range(20):
        current: auto = create(17)
        saved: auto = choose_native(current, index % 2 == 0)
        current = create(31)
        assert(current.read() == 31)
        if index % 2 == 0:
            assert(saved.read() == 17)
        else:
            assert(saved.read() == 83)

def scope(early: bool) -> None:
    current: auto = create(10)
    saved: auto = current
    current = create(20)
    current.add(2)
    assert(read(saved) == 10)
    assert(borrow(saved).read() == 10)
    assert(generic_read(saved) == 10)
    assert(read(current) == 22)
    saved = create(30)
    assert(read(saved) == 30)
    alias: auto = current
    assert(read(current) == 22)
    alias.reset(99)
    mutate(alias)
    assert(alias.read() == 100)
    another: auto = owned(early)
    assert(another.read() == 3 or another.read() == 4)
    if early:
        return
    another.add(1)

def loop() -> None:
    for index in range(1000):
        item: auto = create(i32(index))
        item.add(1)
        assert(item.read() == i32(index) + 1)

def failed_creation() -> None:
    unsafe:
        handle: auto = audit.tp_resource_create(-1)
        if not audit.tp_resource_valid(handle):
            return
        item: auto = NativeBuffer(handle, -1)

@resource(release_token)
struct Token:
    number: i32
    metadata: f64
    active: bool

def release_token(value: Token) -> None:
    unsafe:
        print(value.number)

def token_scope() -> None:
    unsafe:
        value: auto = Token(42, 0.0 / 0.0, True)
    # The unsafe block's local binding is scoped inside the block.

@test
def resource_case() -> None:
    item: auto = create(5)
    assert(item.read() == 5)

def main() -> None:
    transfer()
    unsafe:
        assert(audit.tp_resource_created() == 50)
        assert(audit.tp_resource_destroyed() == 50)
        assert(audit.tp_resource_live() == 0)
    scope(True)
    scope(False)
    loop()
    failed_creation()
    token_scope()
    unsafe:
        CPP_CHECK
        assert(audit.tp_resource_live() == 0)
        assert(audit.tp_resource_created() == audit.tp_resource_destroyed())
    print("resources passed")
'''
    for language, native in (("c", "native.c"), ("cpp", "native.cpp")):
        binding.write_text((example / "binding.tp").read_text().replace('import c "native.h"', f'import {language} "native.h"'))
        cpp_check = "assert(audit.resource_example.twice(3) == 6)" if language == "cpp" else "assert(True)"
        main.write_text(source.replace("IMPORT", f'import {language} "native.h" as audit').replace("CPP_CHECK", cpp_check))
        run(clang, "-c", example / native, "-o", native_object)
        arguments = ["--link-object", native_object]
        run(compiler, main, "--check", *arguments)
        report = run(compiler, main, "--explain-memory", *arguments).stdout
        assert "trusted parameter 0: reads; noescape" in report and "releaser:" in report
        choice = re.search(r"(?m)^choose_native: scalar/aggregate.*(?:\n  .*)*", report)
        assert choice, "missing choose_native report"
        assert "physical Buffer certificate: carriers=" in choice[0], choice[0]
        assert re.search(r"ownership transfer:.*borrowed=[1-9]\d*.*fresh=[1-9]\d*", choice[0]), choice[0]
        run(compiler, main, "-o", binary, *arguments)
        assert run(binary).stdout == "42\nresources passed\n"
        for mode, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
            run(compiler, main, mode, "-o", artifact, *arguments)
            for optimization in ("-O0", "-O3"):
                run(clang, optimization, artifact, native_object, runtime, "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
                assert run(binary).stdout == "42\nresources passed\n"
        instrumented = directory / "native-sanitized.o"
        run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-c", example / native, "-o", instrumented)
        runtime_sources = sorted((root / "runtime/src").glob("*.c"))
        run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir, instrumented,
            *runtime_sources, "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
            "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
        assert run(binary).stdout == "42\nresources passed\n"
        run(hiss, "check", main, "--compiler", compiler, "--tools", tools, *arguments)
        run(hiss, "test", main, "--compiler", compiler, "--tools", tools, *arguments, contains="1 passed")
        run(hiss, "build", main, "--compiler", compiler, "--tools", tools, "-o", binary, *arguments, contains="BUILD")
        run(hiss, "build", main, "--compiler", compiler, "--tools", tools, "-o", binary, *arguments, contains="FRESH")

    bad = directory / "bad.tp"
    failures = [
        ("def bad() -> None:\n    a: auto = create(1)\n    b: auto = a\n    a.add(1)\n    print(b.read())\n", "live read reference"),
        ("def bad() -> None:\n    a: auto = create(1)\n    b: auto = a\n    b.add(1)\n    print(a.read())\n", "live read reference"),
        ("def use(a: NativeBuffer, b: NativeBuffer) -> None:\n    a.add(1)\n    print(b.read())\ndef bad() -> None:\n    a: auto = create(1)\n    use(a, a)\n", "overlapping resource arguments"),
        ("def bad(value: NativeBuffer) -> i32*:\n    unsafe:\n        return value.handle\n", "expected i32*"),
        ("def bad(value: NativeBuffer) -> None:\n    unsafe:\n        audit.tp_resource_read(value.handle)\n", "noescape external contract"),
        ("@resource(release_child)\nstruct Child:\n    context: audit.TpResource*\ndef release_child(value: Child) -> None:\n    return\ndef bad(value: NativeBuffer) -> Child:\n    unsafe:\n        return Child(value.handle)\n", "aggregate lifetime or ownership transfer"),
        ("def bad(value: NativeBuffer) -> NativeBuffer:\n    unsafe:\n        return NativeBuffer(value.handle, 1)\n", "aggregate lifetime or ownership transfer"),
    ]
    prefix = 'from binding import NativeBuffer, create\nimport c "native.h" as audit\n'
    for declaration, message in failures:
        bad.write_text(prefix + declaration)
        run(compiler, bad, "--check", failure=True, contains=message)

    # The allocation effect of an automatic releaser is part of no_alloc.
    bad.write_text('''@extern("C")
def destroy(value: i32) -> None
@resource(release)
struct R:
    value: i32
def release(value: R) -> None:
    unsafe:
        destroy(value.value)
@no_alloc
def bad() -> None:
    unsafe:
        value: auto = R(1)
''')
    run(compiler, bad, "--check", failure=True, contains="@no_alloc function may allocate")
    bad.write_text('''@resource(release)
struct R:
    value: i32
@no_alloc
def release(value: R) -> None:
    return
@no_alloc
def valid() -> None:
    unsafe:
        value: auto = R(1)
''')
    run(compiler, bad, "--check")

print("C/C++ resource ELF, O0/O3, sanitizer, contract and Hiss checks passed")
