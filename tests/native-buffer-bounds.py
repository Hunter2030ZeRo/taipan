"""Exercise the direct and checked Buffer paths with the same LLVM backend."""
from pathlib import Path
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, text=True, timeout=60)
    if error is None:
        assert result.returncode == 0, (args, result.stdout, result.stderr)
    else:
        assert result.returncode == 1 and error in result.stderr, (args, result.returncode, result.stderr)
    return result.stdout


proven = """def fill() -> None:
    b: auto = Buffer(4)
    for i in range(b.length()):
        b.write(i, 255)
    i: i64 = 0
    while i < b.length():
        assert(b.read(i) == 255)
        i = i + 1
    for j in range(3, -1, -1):
        b.write(j, b.read(j))
    b.write(1, 100)
    saved: auto = b
    b = Buffer(1)
    assert(saved.read(1) == 100)
    assert(b.read(0) == 0)

def guarded(i: i64, byte: u32) -> u32:
    b: auto = Buffer(3)
    if i < 0:
        return 0
    if i >= b.length():
        return 0
    if byte > 255:
        return 0
    b.write(i, byte)
    return b.read(i)

def mixed(flag: bool) -> u32:
    b: auto = Buffer(8)
    if flag:
        b = Buffer(4)
    b.write(3, 18)
    return b.read(3)

def main() -> None:
    fill()
    assert(guarded(2, 250) == 250)
    assert(guarded(-1, 88) == 0)
    assert(guarded(3, 88) == 0)
    assert(guarded(1, 256) == 0)
    assert(mixed(True) == 18 and mixed(False) == 18)
    print("ok")
"""

# Each case looks safe on some path or at an earlier point in the routine.
# The checked helper must survive and reject the actual failing access.
failures = [
    ("write", """def main() -> None:
    b: auto = Buffer(2)
    for i in range(3):
        b.write(i, 3)
"""),
    ("write", """def main() -> None:
    b: auto = Buffer(1)
    v: u32 = 255
    for i in range(2):
        b.write(0, v)
        v = v + 1
"""),
    ("read", """def main() -> None:
    b: auto = Buffer(1)
    i: i64 = 0
    unsafe:
        p: auto = &i
        *p = -1
    print(b.read(i))
"""),
    ("read", """def probe(flag: bool) -> u32:
    b: auto = Buffer(8)
    if flag:
        b = Buffer(1)
    return b.read(2)

def main() -> None:
    print(probe(True))
"""),
    ("read", """def main() -> None:
    b: auto = Buffer(2)
    i: i64 = 0
    while i < 2:
        b.read(i)
        b = Buffer(1)
        i = i + 1
"""),
    ("read", """def main() -> None:
    b: auto = Buffer(0)
    print(b.read(0))
"""),
]

with tempfile.TemporaryDirectory(prefix="bounds ", dir=work) as temp:
    source, ir, binary = [Path(temp) / name for name in ("main.tp", "main.ll", "program")]
    link = [ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    source.write_text(proven)
    summary = run(compiler, source, "--explain-memory")
    assert "Buffer bounds: proven=7; runtime checks=0" in summary, summary
    assert summary.count("Buffer bounds: proven=2; runtime checks=0") == 2, summary
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "__taipan_buffer_read" not in code and "__taipan_buffer_write" not in code
    assert "load i8," in code and "store i8 " in code
    for level in ("-O0", "-O3", "-fsanitize=address,undefined"):
        run(clang, level, *link)
        assert run(binary) == "ok\n"
    if embedded:
        for mode in ("off", "thin"):
            run(compiler, source, "--lto", mode, "-o", binary)
            assert run(binary) == "ok\n"
    for operation, program in failures:
        source.write_text(program)
        run(compiler, source, "--emit-llvm", "-o", ir)
        assert f"@__taipan_buffer_{operation}(" in ir.read_text(), program
        run(clang, "-O3", *link)
        run(binary, error="out of bounds")
