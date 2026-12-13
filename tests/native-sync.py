"""Exercise shared locks, Task lifetimes, lexical cleanup and synchronization diagnostics."""
from pathlib import Path
import os
import re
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


with tempfile.TemporaryDirectory(prefix="sync ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "sync.ll", "program")]
    program = root / "tests/native-sync.tp"
    run(compiler, program, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    for op in ("create", "lock", "unlock", "free"):
        assert "@__taipan_sync_" + op + "(" in code
    report = run(compiler, program, "--explain-memory")
    assert "synchronized access to Mutex[i32]" in report and "synchronized access to RwLock[i32]" in report
    assert "shared read; unlock checked on every exit" in report
    proof = run(compiler, root / "examples/sync.tp", "--explain-memory").split("main:")[-1]
    assert "physical Buffer certificate: carriers=" in proof and "guarded releases=0" in proof
    libraries = ["-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    for level in ("-O0", "-O3"):
        run(clang, level, ir, runtime, *libraries)
        assert run(binary) == "ok\n"

    sources = sorted((root / "runtime/src").glob("*.c"))
    includes = ["-I" + str(root / "runtime/include"), "-I" + str(root / "frontend/include")]
    for sanitizer in ("address,undefined", "thread"):
        if sanitizer == "thread" and os.environ.get("TAIPAN_TEST_TSAN") != "1":
            continue
        # Apply instrumentation to Taipan code as well as the C runtime.
        attributes = "sanitize_thread" if sanitizer == "thread" else "sanitize_address"
        instrumented, count = re.subn(r"^(define .*\)) \{$", r"\1 " + attributes + " {", code, flags=re.M)
        assert count > 0 and count == len(re.findall(r"^define ", code, flags=re.M))
        ir.write_text(instrumented)
        run(clang, "-O1", "-g", "-fsanitize=" + sanitizer, "-fno-omit-frame-pointer",
            ir, *sources, *includes, *libraries)
        assert run(binary) == "ok\n"

    if embedded:
        for lto in ("off", "thin"):
            run(compiler, program, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"
        run(compiler, root / "examples/sync.tp", "-o", binary)
        assert run(binary) == "2000\n"

    # Two readers must be able to enter before either releases the lock.
    run(clang, "-O2", root / "tests/sync-readers.c", runtime, *includes, *libraries)
    run(binary)

    prefix = """from std.sync import Mutex, RwLock
from std.time import sleep_ms
from std.concurrent import Task, Executor
struct Data:
    field: i32
    def change(self) -> None:
        self.field = 1
def acquire(lock: Mutex[i32]) -> None:
    with lock.lock() as n:
        n = 1
def wait() -> None:
    sleep_ms(0)
def main() -> None:
    lock: auto = Mutex[i32](0)
    cell: auto = RwLock[i32](1)
    data: auto = RwLock[Data](Data(4))
    xs: auto = RwLock[Array[i32, 1]]([42])
    """
    for body, msg in (
        ("with cell.read() as n:\n        n = 2", "read-only"),
        ("with cell.read() as n:\n        for n in range(2):\n            print(n)", "read-only"),
        ("with data.read() as d:\n        d.field = 2", "read-only"),
        ("with data.read() as d:\n        d.change()", "read-only"),
        ("with xs.read() as row:\n        row[0] = 4", "read-only"),
        ("with cell.read() as n:\n        unsafe:\n            p: auto = &n", "read-only"),
        ("with lock.read() as n:\n        print(n)", "use lock()"),
        ("with cell.lock() as n:\n        print(n)", "use lock()"),
        ("with cell.read(1) as n:\n        print(n)", "without arguments"),
        ("lock.lock()", "only in a with block"),
        ("with cell.read() as n:\n        print(n)\n    print(n)", "unknown"),
        ("with lock.lock() as n:\n        n = True", "expected i32"),
        ("with lock.lock() as n:\n        with cell.read() as v:\n            print(v)", "while holding a lock"),
        ("with lock.lock() as n:\n        acquire(lock)", "while holding a lock"),
        ("with cell.read() as n:\n        wait()", "while holding a lock"),
        ("with cell.read() as n:\n        sleep_ms(1)", "while holding a lock"),
        ("e: auto = Executor(mode=\"local\")\n    with lock.lock() as n:\n        t: auto = Task(wait, executor=e)", "while holding a lock"),
        ("e: auto = Executor(mode=\"local\")\n    t: auto = Task(wait, executor=e)\n    with lock.lock() as n:\n        t.join()", "while holding a lock"),
        ("m: auto = Mutex[i32](True)", "expected i32"),
        ("m: auto = RwLock[Buffer](Buffer(4))", "plain data"),
        ("m: auto = Mutex[Mutex[i32]](lock)", "plain data"),
    ):
        source.write_text(prefix + body + "\n")
        run(compiler, source, "--check", error=msg)
    source.write_text("from std.sync import Mutex\n@no_alloc\ndef main() -> None:\n    m: auto = Mutex[i32](1)\n")
    run(compiler, source, "--check", error="may allocate")
