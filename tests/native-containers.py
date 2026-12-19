"""Own fixed Buffer arrays and record vectors. Check field-view lifetimes."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, error, result.stderr)
        assert "internal compiler error" not in result.stderr
    return result


with tempfile.TemporaryDirectory(prefix="managed containers ", dir=work) as directory:
    base = Path(directory)
    os.environ.update(XDG_CACHE_HOME=str(base / "cache"), ASAN_OPTIONS="detect_leaks=1", UBSAN_OPTIONS="halt_on_error=1")
    binary, ir, bad = base / "run", base / "test.ll", base / "invalid.tp"
    source = root / "tests/native-containers.tp"
    expected = "2\n2\n44\n4\n3\n4\n3\n3\n5\n17\nX\n42\nhello\n5\n20\n42\n8\n11\n33\n66\n77\n8\n6\n"
    if embedded:
        run(compiler, root / "examples/managed-containers.tp", "-o", binary)
        assert run(binary).stdout == "original\n42\n7\n"
        for attempt in range(2):
            report = run(compiler, source, "--incremental", "--time-report", "-o", binary)
            stats = json.loads(report.stderr.split("taipanc timings: ")[1])
            if attempt:
                assert stats["ownership_hits"] > 0 and not stats["ownership_misses"], stats
                assert stats["slice_hits"] and stats["module_hits"], stats
            assert run(binary).stdout == expected
    run(compiler, source, "--emit-llvm", "-o", ir)
    libs = ["-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(clang, "-O3", ir, runtime, *libs)
    assert run(binary).stdout == expected
    # Request ASan instrumentation on the emitted functions as well as the C runtime.
    ir.write_text(re.sub(r"(?m)^(define .*) \{$", r"\1 sanitize_address {", ir.read_text()))
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
        "-I" + str(root / "runtime/include"), *libs)
    assert run(binary).stdout == expected

    invalid = [
        ("""
from std.sync import Mutex

struct View:
    data: Slice[i32]

def main() -> None:
    xs: auto = Vec[i32]()
    xs.append(7)
    guard: auto = Mutex[Vec[i32]](xs)
    initial: Array[i32, 1] = [0]
    saved: auto = View(initial[:])
    with guard.lock() as buf:
        saved = View(buf[:])
    print(saved.data[0])
""", "escape"),
        ("""
def main() -> None:
    xs: auto = [Buffer(1), Buffer(2)]
    prev: auto = xs[1]
    xs[-1].write(0, 2)
    print(prev.read(0))
""", "live aggregate"),
        ("""
struct View:
    data: Slice[i32]
def bad() -> View:
    a: Array[i32, 2] = [1, 2]
    return View(a[:])
""", "function-local"),
        ("""
struct View:
    data: Slice[i32]
def main() -> None:
    a: auto = Vec[i32]()
    a.append(7)
    saved: auto = View(a[:])
    a.append(8)
    print(saved.data[0])
""", "live aggregate"),
        ("""
struct View:
    data: Slice[i32]

def main() -> None:
    initial: Array[i32, 1] = [0]
    v: auto = View(initial[:])
    for i in range(3):
        xs: Array[i32, 1] = [i32(i)]
        now: auto = View(xs[:])
        print(v.data[0])
        v = now
""", "later loop iteration"),
        ("""
struct View:
    data: Slice[i32]
    def bad(self) -> None:
        a: Array[i32, 2] = [0, 1]
        self.data = a[:]
""", "function-local"),
        ("""
struct View:
    data: Slice[i32]
def bad() -> None:
    rows: auto = Vec[View]()
    view: auto = rows[:]
""", "cannot slice a Vec"),
        ("""
struct Row:
    data: Buffer
def bad(rows: Vec[Row]) -> None:
    rows[:][0].data.write(0, 1)
""", "read-only"),
        ("""
def bad(i: i64) -> None:
    data: auto = [Buffer(3), Buffer(3)]
    saved: auto = data[1]
    data[i].write(0, 4)
    print(saved.length())
""", "live aggregate"),
        ("""
struct View:
    data: Slice[i32]
def wrap(s: Slice[i32]) -> View:
    return View(s)
def bad() -> View:
    xs: auto = Vec[i32]()
    return wrap(xs[:])
""", "function-local"),
    ]
    for program, diagnostic in invalid:
        bad.write_text(program)
        run(compiler, bad, "--check", error=diagnostic)
