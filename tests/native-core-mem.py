"""Check core.mem target layout, typed moves, pointer effects and count guards."""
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


program = """import core.mem as m
from core.mem import size_of as size, copy

struct Trio:
    a: u8
    b: u8
    c: u8

    def mark(self) -> None:
        unsafe:
            change(&self.a)

struct Padded:
    a: u8
    b: u32

@no_alloc
def stride[T]() -> usize:
    return size[T]()

@no_alloc
def move(dst: u8*, src: u8*, count: isize) -> None:
    unsafe:
        copy(dst, src, count)

@no_alloc
def change(p: u8*) -> None:
    unsafe:
        m.fill(p, 255, 1)

def main() -> None:
    n: usize = size[Padded]()
    assert(n == 8 and m.align_of[Padded]() == 4)
    assert(size[Array[u16, 3]]() == 6)
    assert(stride[u32]() == 4 and size[i32*]() == 8)
    assert(m.align_of[bool]() == 1 and size[char]() == 4)
    src: Padded = Padded(11, 4294967295)
    dst: Padded = Padded(0, 0)
    trio: Trio = Trio(1, 2, 3)
    unsafe:
        copy(&dst, &src, usize(1))
        move(&trio.b, &trio.a, 2)
        m.fill(&trio.a, 19, 0)
        move(&trio.b, &trio.c, 0)
    assert(dst.a == 11 and dst.b == 4294967295)
    assert(trio.a == 1 and trio.b == 1 and trio.c == 2)
    unsafe:
        change(&trio.c)
    assert(trio.c == 255)
    trio.mark()
    assert(trio.a == 255)
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="core mem ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "mem.ll", "program")]

    def compile_ir(level):
        run(clang, level, ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)

    source.write_text(program)
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "@llvm.memmove." in code and "@llvm.memset." in code
    assert "@malloc(" not in code and "@calloc(" not in code
    for level in ("-O0", "-O3"):
        compile_ir(level)
        assert run(binary) == "ok\n"
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"

    for expr, error in (
        ("m.copy(&x, &y, 1)", "expected i32*, got u32*"),
        ("m.copy(&p, &p, 1)", "plain data"),
        ("m.copy(&s, &s, 1)", "plain data"),
        ("m.copy(&x, &x, -1)", "count is out of range"),
        ("m.copy(&x, &x, u64(18446744073709551615))", "count is out of range"),
        ("m.fill(&b, 0, True)", "count must be an integer"),
        ("m.fill(&b, 256, 1)", "out of range"),
        ("m.fill(&x, 0, 1)", "u8* destination"),
        ("m.fill(&b, 1)", "three arguments"),
        ("print(m.size_of[Buffer]())", "plain data"),
        ("print(m.size_of[str]())", "plain data"),
        ("print(m.align_of())", "requires a type argument"),
        ("print(m.size_of[i32, i64]())", "one type"),
        ("print(m.size_of[i32](1))", "no values"),
    ):
        source.write_text(f"""import core.mem as m
def main() -> None:
    x: i32 = 0
    y: u32 = 1
    b: u8 = 2
    s: Optional[i32] = None
    unsafe:
        p: i32* = &x
        {expr}
""")
        run(compiler, source, "--check", error=error)

    for call in ("copy(p, p, 1)", "fill(p, 0, 1)"):
        source.write_text(f"""import core.mem
def wrong(p: u8*) -> None:
    core.mem.{call}
""")
        run(compiler, source, "--check", error="require unsafe")

    # Reject before touching memory, including lengths that fit in i64 but
    # cannot be multiplied by the element size.
    for operation, kind, count in (
        ("fill(&b, 0, n)", "i16", -1),
        ("fill(&b, 0, n)", "u64", 2**64 - 1),
        ("copy(&x, &y, n)", "u64", 2**61),
    ):
        source.write_text(f"""import core.mem
def bad(n: {kind}) -> None:
    b: u8 = 1
    x: u64 = 0
    y: u64 = 1
    unsafe:
        core.mem.{operation}

def main() -> None:
    bad({count})
""")
        run(compiler, source, "--emit-llvm", "-o", ir)
        compile_ir("-O3")
        run(binary, error="overflow")
