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
    assert "replaces payload without copying" in report
    for resource in ("Buffer", "Vec[i32]", "Box[i32]"):
        assert re.search(r"protected " + re.escape(resource) + r" at value \d+ moved into lock without copying", report)
        assert re.search(r"protected " + re.escape(resource) + r" at value \d+ borrow ends before unlock", report)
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
        run(compiler, root / "examples/sync-managed.tp", "--lto", "thin", "-o", binary)
        assert run(binary) == "200\n201\n200\n"

    run(compiler, root / "examples/sync-managed.tp", "--emit-llvm", "-o", ir)
    demo = ir.read_text()
    assert "@__taipan_vec_clone(" not in demo
    for op in ("buffer_free", "vec_free", "alloc_free"):
        assert demo.count("call void @__taipan_" + op + "(") == 1
    assert demo.count("call void @__taipan_sync_free(") == 3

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
        ("m: auto = RwLock[str](\"text\")", "plain data"),
        ("m: auto = Mutex[Mutex[i32]](lock)", "plain data"),
    ):
        source.write_text(prefix + body + "\n")
        run(compiler, source, "--check", error=msg)
    source.write_text("from std.sync import Mutex\n@no_alloc\ndef main() -> None:\n    m: auto = Mutex[i32](1)\n")
    run(compiler, source, "--check", error="may allocate")

    # Moving into a lock consumes the last use of the unprotected identity.
    managed = """from std.sync import Mutex, RwLock
from std.concurrent import Task, Executor
from alloc import Box

struct Pair:
    a: Buffer
    b: Buffer

def read(b: Buffer) -> u32:
    return b.read(0)

def alias(b: Buffer) -> Buffer:
    return b

def tail(s: Slice[i32]) -> Slice[i32]:
    return s[1:]

def write(b: Buffer) -> None:
    b.write(0, 100)

def ignore(buf: Buffer) -> None:
    return

def mutate_hidden(buf: Buffer) -> None:
    z: auto = alias(buf)
    z.write(0, 13)

def main() -> None:
    b: auto = Buffer(1)
    v: auto = Vec[i32]()
    v.append(12)
    p: auto = Box[i32](11)
    """
    for body, msg in (
        ("x: auto = Mutex[Buffer](b)\n    print(b.read(0))", "live reference"),
        ("old: auto = b\n    x: auto = Mutex[Buffer](b)\n    print(old.length())", "live reference"),
        ("other: auto = Pair(b, Buffer(1))\n    x: auto = Mutex[Buffer](b)\n    print(other.a.read(0))", "live reference"),
        ("v1: auto = v[:]\n    x: auto = Mutex[Vec[i32]](v)\n    print(v1[0])", "live reference"),
        ("alias_b: auto = alias(b)\n    x: auto = RwLock[Buffer](alias_b)\n    print(b.read(0))", "live reference"),
        ("x: auto = RwLock[Buffer](b)\n    with x.read() as d:\n        tmp: auto = d", "escape"),
        ("x: auto = RwLock[Buffer](b)\n    with x.read() as d:\n        write(d)", "read-only"),
        ("ex: auto = Executor(mode=\"local\")\n    t: auto = Task(read, b, executor=ex)\n    x: auto = Mutex[Buffer](b)\n    print(t.join())", "live Task capture"),
        ("x: auto = Mutex[Buffer](b)\n    with x.lock() as d:\n        y: auto = RwLock[Buffer](d)", "escape"),
        ("x: auto = Mutex[Box[i32]](p)\n    y: auto = Mutex[Box[i32]](p)", "live reference"),
        ("x: auto = RwLock[Buffer](b)\n    with x.read() as d:\n        d = Buffer(4)", "read-only"),
        ("x: auto = Mutex[Buffer](Buffer(1))\n    old: auto = b\n    with x.lock() as d:\n        d = b\n    print(old.length())", "live reference"),
        ("x: auto = RwLock[Box[i32]](Box[i32](1))\n    with x.write() as d:\n        d = p\n    print(*p)", "live reference"),
        ("x: auto = Mutex[Vec[i32]](Vec[i32]())\n    a: auto = v[:]\n    with x.lock() as d:\n        d = v\n    print(a[0])", "live reference"),
        ("x: auto = Mutex[Buffer](b)\n    with x.lock() as d:\n        d.write(0, 14)\n        z: auto = alias(d)", "escape"),
        ("pair: auto = Pair(b, Buffer(2))\n    g: auto = Mutex[Buffer](pair.a)\n    print(pair.a.length())", "live reference"),
        ("pool: auto = Executor(mode=\"thread\")\n    t: auto = Task(ignore, b, executor=pool)\n    x: auto = Mutex[Buffer](b)\n    t.join()", "live Task capture"),
        ("e: auto = Executor(mode=\"local\")\n    m: auto = RwLock[Buffer](b)\n    with m.read() as h:\n        t: auto = Task(read, h, executor=e)", "escape"),
        ("g: auto = RwLock[Buffer](b)\n    with g.read() as x:\n        mutate_hidden(x)", "read-only"),
        ("pair: auto = Pair(b, b)\n    g: auto = Mutex[Buffer](pair.a)\n    print(pair.b.length())", "live reference"),
        ("x: auto = RwLock[Vec[i32]](v)\n    with x.read() as data:\n        data.append(42)", "read-only"),
        ("x: auto = RwLock[Vec[i32]](v)\n    with x.read() as data:\n        data.pop()", "read-only"),
        ("x: auto = RwLock[Vec[i32]](v)\n    with x.read() as data:\n        data[0] = 2", "read-only"),
        ("x: auto = RwLock[Box[i32]](p)\n    with x.read() as data:\n        *data = 1", "read-only"),
        ("x: auto = RwLock[Buffer](b)\n    with x.read() as data:\n        data.write(0, 7)", "read-only"),
        ("x: auto = Mutex[Vec[i32]](v)\n    with x.lock() as data:\n        sub: auto = data[:]\n        data[0] = 10\n        print(sub[0])", "live"),
        ("x: auto = RwLock[Vec[i32]](v)\n    with x.write() as data:\n        sub: auto = tail(data[:])\n        data.append(2)\n        print(len(sub))", "live"),
        ("x: auto = RwLock[Vec[i32]](v)\n    other: auto = Vec[i32]()\n    out: auto = other[:]\n    with x.read() as data:\n        out = data[:]\n    print(out[0])", "escape"),
        ("x: auto = Mutex[Vec[i32]](v)\n    other: auto = Vec[i32]()\n    out: auto = other[:]\n    with x.lock() as data:\n        out = tail(data[:])\n    print(len(out))", "escape"),
        ("x: auto = Mutex[Buffer](b)\n    with x.lock() as data:\n        a: auto = Pair(data, Buffer(1))", "cannot escape"),
        ("x: auto = Mutex[Buffer](b)\n    with x.lock() as data:\n        b = data", "cannot escape"),
        ("x: auto = Mutex[Buffer](b)\n    with x.lock() as data:\n        e: auto = Executor(mode=\"local\")", "while holding a lock"),
        ("x: auto = Mutex[Vec[i32]](v)\n    other: auto = Vec[i32]()\n    out: auto = other[:]\n    with x.lock() as data:\n        out = data[:]\n        data = Vec[i32]()\n    print(out[0])", "escape"),
        ("x: auto = Mutex[Vec[Vec[i32]]](Vec[Vec[i32]]())\n    with x.lock() as rows:\n        rows.append(Vec[i32]())\n        old: auto = rows[0][:]\n        rows[0].append(7)\n        print(len(old))", "live"),
        ("x: auto = Mutex[Buffer](b)\n    again: auto = b", "live reference"),
        ("x: auto = Mutex[Buffer](b)\n    if v[0] > 0:\n        print(b.length())", "live reference"),
        ("for i in range(2):\n        x: auto = Mutex[Buffer](b)", "live reference"),
        ("x: auto = RwLock[Box[i32]](p)\n    print(*p)", "live reference"),
    ):
        source.write_text(managed + body + "\n")
        run(compiler, source, "--check", error=msg)

    for routine, msg in (
        ("def take(buf: Buffer) -> Mutex[Buffer]:\n    return Mutex[Buffer](buf)", "borrowed parameter"),
        ("def replace(m: Mutex[Buffer], b: Buffer) -> None:\n    with m.lock() as buf:\n        buf = b", "borrowed parameter"),
        ("def leak(m: RwLock[Vec[i32]]) -> Slice[i32]:\n    with m.read() as v:\n        return v[:]", "cannot return a Slice"),
        ("def leak(m: Mutex[Buffer]) -> Buffer:\n    with m.lock() as buf:\n        return buf", "cannot escape"),
        ("def leak(m: RwLock[Vec[i32]]) -> Vec[i32]:\n    with m.read() as v:\n        return v", "cannot escape"),
    ):
        source.write_text("from std.sync import Mutex, RwLock\n" + routine + "\n")
        run(compiler, source, "--check", error=msg)
