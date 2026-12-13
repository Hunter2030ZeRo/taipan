"""Check typed raw pointer intrinsics, derived pointer effects and escape analysis."""
from pathlib import Path
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, text=True, timeout=60)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert "internal compiler error" not in result.stderr, result.stderr
    return result.stdout


program = """import core.ptr as ptr
from core.ptr import null as empty, offset as advance

@no_alloc
def shift(p: i32*, by: i8) -> i32*:
    unsafe:
        return advance(p, by)

@no_alloc
def next(p: i32*, by: u8) -> i32*:
    unsafe:
        return ptr.offset(p, by)

struct Cell:
    value: i32
    def increment(self) -> None:
        unsafe:
            p: i32* = shift(&self.value, 0)
            *p = *p + 1

def main() -> None:
    cell: Cell = Cell(41)
    old: Cell = cell
    cell.increment()
    assert(cell.value == 42 and old.value == 41)
    unsafe:
        p: auto = &cell.value
        absent: auto = empty[i32]()
        assert(ptr.is_null(absent))
        assert(not ptr.equal(p, absent))
        assert(ptr.is_null(ptr.null[i32*]()))
        end: auto = next(p, 1)
        assert(not ptr.equal(end, p))
        assert(ptr.equal(shift(end, -1), p))
        assert(*advance(p, isize(0)) == 42)
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="core ptr ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "ptr.ll", "program")]
    source.write_text(program)
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "getelementptr i32, ptr" in code and "icmp eq ptr" in code
    assert "sext i8" in code and "zext i8" in code
    assert "__taipan_ptr_" not in code and "ptrtoint" not in code and "inttoptr" not in code
    for level in ("-O0", "-O3"):
        run(clang, level, ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "ok\n"
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"

    for expr in ("ptr.null[i32]()", "ptr.is_null(p)", "ptr.equal(p, p)", "ptr.offset(p, 0)"):
        source.write_text(f"import core.ptr as ptr\ndef bad(p: i32*) -> None:\n    result: auto = {expr}\n")
        run(compiler, source, "--check", error="requires unsafe")

    for expr, error in (
        ("ptr.null()", "explicit pointee type"),
        ("ptr.null[i32, i64]()", "one pointee type"),
        ("ptr.null[i32](1)", "takes no arguments"),
        ("ptr.null[None]()", "pointer target"),
        ("ptr.null[Buffer]()", "pointer target"),
        ("ptr.null[Slice[i32]]()", "pointer target"),
        ("ptr.is_null(0)", "pointer argument"),
        ("ptr.is_null()", "one pointer"),
        ("ptr.equal(&x, ptr.null[u32]())", "expected i32*, got u32*"),
        ("ptr.equal(&x)", "two pointers"),
        ("ptr.offset(&x)", "integer element count"),
        ("ptr.offset(&x, True)", "integer element count"),
        ("ptr.offset(&x, 1.0)", "integer element count"),
        ("ptr.offset(&x, 0)", "function-local storage"),
        ("shift(&x, 1)", "function-local storage"),
    ):
        source.write_text(f"""import core.ptr as ptr
def shift(p: i32*, by: isize) -> i32*:
    unsafe:
        return ptr.offset(p, by)
def bad() -> i32*:
    x: i32 = 0
    unsafe:
        return {expr}
""")
        run(compiler, source, "--check", error=error)

    source.write_text("""import core.ptr as ptr
def bad(out: i32**) -> None:
    x: i32 = 1
    unsafe:
        slot: auto = ptr.offset(out, 0)
        *slot = ptr.offset(&x, 0)
""")
    run(compiler, source, "--check", error="local pointer escapes")
