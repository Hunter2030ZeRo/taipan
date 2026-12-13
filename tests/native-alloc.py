"""Check Box ownership, unsafe allocations, diagnostics and release under sanitizers."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=60,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "halt_on_error=1"})
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert "internal compiler error" not in result.stderr, result.stderr
    return result.stdout


with tempfile.TemporaryDirectory(prefix="allocator ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "box.ll", "program")]
    program = root / "tests/native-alloc.tp"
    run(compiler, program, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "call ptr @__taipan_alloc_zeroed(" in code and "call void @__taipan_alloc_free(" in code
    report = run(compiler, program, "--explain-memory")
    assert "update: " in report and "write permissions checked:" in report
    for level in ("-O0", "-O3"):
        run(clang, level, ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "ok\n"
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        ir, root / "runtime/src/alloc.c", "-I" + str(root / "runtime/include"), runtime,
        "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "ok\n"
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, program, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"
        run(compiler, root / "examples/allocation.tp", "-o", binary)
        assert run(binary) == "42\n7\n7\n"

    prefix = """from alloc import Box, allocate, deallocate
from core import ptr

def release(p: i32*) -> None:
    unsafe:
        deallocate(p)

def identity(b: Box[i32]) -> Box[i32]:
    return b

def change(b: Box[i32]) -> None:
    *b = 8

"""
    for body, message in (
        ("*a = 1\n    print(*b)", "live read reference"),
        ("change(a)\n    print(*b)", "live read reference"),
        ("*b = 1", "read-only"),
        ("*identity(b) = 1", "read-only"),
        ("c: auto = identity(b)\n    *c = 1", "read-only"),
        ("change(identity(b))", "read-only"),
        ("a.get()", "unknown Box method"),
        ("a.set(1)", "unknown Box method"),
        ("p: auto = allocate[i32]()", "requires unsafe"),
        ("deallocate(1)", "requires unsafe"),
        ("unsafe:\n        deallocate(a)", "pointer to plain data"),
        ("unsafe:\n        deallocate(&a)", "value type"),
        ("unsafe:\n        deallocate(&x)", "cannot deallocate function-local storage"),
        ("unsafe:\n        release(ptr.offset(&x, 0))", "cannot deallocate function-local storage"),
        ("unsafe:\n        allocate[i32](-1)", "count is out of range"),
        ("unsafe:\n        allocate[i32](False)", "count must be an integer"),
        ("unsafe:\n        allocate[i32](1, 2)", "optional element count"),
        ("unsafe:\n        allocate[i32*]()", "plain data"),
        ("unsafe:\n        allocate[Box[i32]]()", "concrete value type"),
        ("unsafe:\n        allocate(1)", "explicit element type"),
    ):
        source.write_text(prefix + f"""def main() -> None:
    a: auto = Box[i32](42)
    b: auto = a
    x: i32 = 4
    {body}
""")
        run(compiler, source, "--check", error=message)

    for body in ("x: auto = Box[i32](42)", "unsafe:\n        p: auto = allocate[i32]()"):
        source.write_text(prefix + f"@no_alloc\ndef main() -> None:\n    {body}\n")
        run(compiler, source, "--check", error="may allocate")

    for value in ("""struct Cell:
    value: Box[i32]
def create() -> Array[Cell, 1]:
    return [Cell(Box[i32](42))]
def main() -> None:
    print(*create()[0].value)
""", """struct Holder:
    cells: Array[Cell, 2]
struct Cell:
    value: Box[i32]
def main() -> None:
    return
"""):
        source.write_text(prefix + value)
        run(compiler, source, "--check", error="Array elements containing managed fields")

    for count in ("-1", "9223372036854775807"):
        source.write_text(prefix + f"""def reserve(n: i64) -> None:
    unsafe:
        p: auto = allocate[i32](n)
        deallocate(p)

def main() -> None:
    reserve({count})
""")
        run(compiler, source, "--emit-llvm", "-o", ir)
        run(clang, "-O3", ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        run(binary, error="invalid allocation size")
