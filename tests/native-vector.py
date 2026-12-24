"""Vec growth, aliases, iteration, managed elements and task/capture lifetimes."""
from pathlib import Path
import json
import re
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


with tempfile.TemporaryDirectory(prefix="vector space ", dir=work) as d:
    binary, ir, invalid = [Path(d) / name for name in ("main", "vec.ll", "bad.tp")]
    source = root / "tests/native-vector.tp"
    run(compiler, source, "--check")
    run(compiler, source, "--emit-llvm", "-o", ir)
    llvm = ir.read_text()
    assert "__taipan_storage_reallocate" in llvm and "__taipan_storage_prepare" in llvm
    assert "__taipan_vec_prepare_append" not in llvm and "__taipan_vec_append" not in llvm
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary) == "ok\n"
    for level in ("-O0", "-O3"):
        run(clang, level, ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "ok\n"
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
        "-I" + str(root / "runtime/include"), "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "ok\n"

    prefix = '''from std.concurrent import Task, Executor
from alloc import Box

def last(xs: Vec[i32]) -> i32:
    return xs[-1]

def change(xs: Vec[i32]) -> None:
    xs[-1] = 3

def read_row(rows: Vec[Vec[i32]]) -> i32:
    return rows[0][:][0]

def tail(xs: Slice[i32]) -> Slice[i32]:
    return xs[:]

def touch(xs: Vec[i32], s: Slice[i32]) -> None:
    xs.append(s[0])

def ident(xs: Vec[i32]) -> Vec[i32]:
    return xs

def main() -> None:
    v: auto = Vec[i32]()
    v.append(2)
'''
    for code, message in (
        ("v.append(True)", "expected i32"),
        ("print(sum(v, start=i64(0)))", "expected i32"),
        ("print(sum(Vec[bool]()))", "numeric elements"),
        ("print(min(Vec[str]()))", "numeric elements"),
        ("print(any(Vec[Vec[i32]]()))", "bool or char elements"),
        ("alias: auto = v\n    v.append(3)\n    print(sum(alias))", "live read"),
        ("print(sum(v, v.pop()))", "live read"),
        ("v.append(1, 2)", "argument count"),
        ("v.pop(0)", "argument count"),
        ("v[False] = 4", "index"),
        ("alias: auto = v\n    alias.append(1)", "read-only"),
        ("alias: auto = v\n    v.pop()\n    print(alias[0])", "live read"),
        ("for x in v:\n        v.append(x)", "live read"),
        ("a: auto = lambda: v.pop()\n    print(a())", "read-only"),
        ("a: auto = lambda: v[0]\n    v[0] = 4\n    print(a())", "live read"),
        ("a: auto = lambda: v\n    print(a()[0])", "borrowed"),
        ("x: auto = Vec[Slice[i32]]()", "Vec elements"),
        ("x: auto = Vec[Buffer]()\n    x.append(Buffer(1))\n    a: auto = x\n    a[0].write(0, 2)", "read-only"),
        ("x: auto = Vec[Buffer]()\n    x.append(Buffer(1))\n    x[:][0].write(0, 2)", "read-only"),
        ("x: auto = Vec[Box[i32]]()\n    x.append(Box[i32](1))\n    *x[:][0] = 2", "read-only"),
        ("x: auto = Vec[Box[i32]]()\n    x.append(Box[i32](1))\n    s: auto = x[:]\n    *x[0] = 2\n    print(*s[0])", "live"),
        ("sl: auto = v[:]\n    v.append(2)\n    print(sl[0])", "live"),
        ("sl: auto = v[::-1]\n    change(v)\n    print(sl[0])", "live"),
        ("sl: auto = tail(v[:])\n    ident(v).pop()\n    print(len(sl))", "live"),
        ("touch(v, v[:])", "overlapping"),
        ("sl: auto = v[:]\n    sl[0] = 4", "read-only"),
        ("sl: auto = v[::0]", "step"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    a: auto = m\n    a[0].append(2)", "read-only"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    r: auto = m[:]\n    r[0][0] = 4", "read-only"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    m[:][0].pop()", "read-only"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    r: auto = m[:]\n    m[0][0] = 7\n    print(r[0][0])", "live"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    f: auto = lambda: m[0].pop()\n    print(f())", "read-only"),
        ("r: auto = v[:]\n    for i in range(2):\n        next: auto = v[:]\n        print(r[0])\n        r = next", "earlier view"),
        ("print(1)\n\ndef bad() -> Slice[i32]:\n    return Vec[i32]()[:]", "function-local"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    r: auto = m[0][:]\n    m[0].append(4)\n    print(r[0])", "live"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    change(m[0])", "detached row"),
        ("m: auto = Vec[Vec[i32]]()\n    m.append(v)\n    e: auto = Executor(mode=\"pool\", workers=2)\n"
         "    job: auto = Task(read_row, m, executor=e)\n    m[0].pop()\n    print(job.join())", "live Task"),
        ("print(1)\n\n@no_alloc\ndef bad(rows: Vec[Vec[i32]]) -> Vec[i32]:\n    return rows[0]", "may allocate"),
        ("x: auto = Vec[Vec[Slice[i32]]]()", "Vec elements"),
        ("print(1)\n\n@no_alloc\ndef bad(xs: Vec[Buffer]) -> Buffer:\n    return xs[0]", "may allocate"),
        ("print(1)\n\n@no_alloc\ndef bad(xs: Slice[Box[i32]]) -> Box[i32]:\n    return xs[0]", "may allocate"),
        ("x: auto = Vec[str](1)", "takes no arguments"),
        ("a: auto = lambda: ident(v).pop()\n    print(a())", "read-only"),
        ("alias: auto = v\n    change(v)\n    print(alias[0])", "live read"),
        ("executor: auto = Executor(mode=\"local\")\n    j: auto = Task(last, v, executor=executor)\n    v.append(2)\n    print(j.join())", "live Task"),
        ("executor: auto = Executor(mode=\"local\")\n    j: auto = Task(change, v, executor=executor)\n    j.join()", "Task"),
    ):
        invalid.write_text(prefix + "    " + code + "\n")
        run(compiler, invalid, "--check", error=message)
    for code, message in (
        ("print(v[-2])", "Vec index out of bounds"),
        ("v.pop()\n    print(min(v))", "non-empty sequence"),
        ("print(max(Vec[i32]()))", "non-empty sequence"),
        ("print(sum(v, start=2147483647))", "overflow"),
        ("v[usize(18446744073709551615)] = 1", "Vec index out of bounds"),
        ("v.pop()\n    v.pop()", "pop from empty Vec"),
    ):
        invalid.write_text(prefix + "    " + code + "\n")
        run(compiler, invalid, "--emit-object", "-o", Path(d) / "bad.o")
        run(clang, Path(d) / "bad.o", runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        run(binary, error=message)

    # The growth policy lives in std/vec.tp. Its compiled body must not use
    # the built-in vector's implicit growth operation.
    run(compiler, root / "std/vec.tp", "--check")
    example = root / "examples/storage-vector.tp"
    run(compiler, example, "--emit-llvm", "-o", ir)
    llvm = ir.read_text()
    assert "__taipan_storage_prepare" in llvm and "__taipan_storage_commit" in llvm
    assert "__taipan_vec_prepare_append" not in llvm and "__taipan_vec_append" not in llvm
    run(clang, "-O3", ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "16\n9\n42\n78\n0\n"

    sequence = root / "tests/native-sequence.tp"
    for _ in range(2):
        run(compiler, sequence, "--incremental", "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "once\nempty\nok\n"

    lookalike = """struct One:
    n: i32
    def length(self) -> i64:
        return 1
    def get(self, i: i64) -> i32:
        return self.n
    def set(self, i: i64, x: i32) -> None:
        self.n = x

def main() -> None:
    a: auto = One(42)
    """
    for protocols, code, message in (
        ("", "print(len(a))", "follows(Sized)"),
        ("Iterable[i32]", "print(a[0])", "follows(Indexable"),
        ("Sized, Indexable[i32]", "for x in a:\n        print(x)", "follows(Iterable"),
        ("Indexable[i32]", "a[0] = 1", "follows(MutableIndexable"),
        ("Indexable[str]", "print(1)", "signature mismatch"),
        ("MutableIndexable[i32]", 'a[0] = "bad"', "expected i32"),
    ):
        declaration = f"@follows({protocols})\n" if protocols else ""
        invalid.write_text(declaration + lookalike + code + "\n")
        run(compiler, invalid, "--check", error=message)
    invalid.write_text("@follows(Sized)\n" + lookalike.replace("return 1", "self.n = 0\n        return 1") + "print(len(a))\n")
    run(compiler, invalid, "--check", error="read-only receiver")
    for conflict in (
        "s: auto = table.slots[:]\n    table[1] = 9\n    print(s[0])",
        "alias: auto = table\n    alias[0] = 1\n    print(table[0])",
        "for n in table:\n        table[0] = 43",
    ):
        invalid.write_text(sequence.read_text().replace("table[1] = 39", conflict))
        run(compiler, invalid, "--check", error="live aggregate")
    invalid.write_text(sequence.read_text().replace("first(v)", "first(Vec[i64]())"))
    run(compiler, invalid, "--check", error="does not follow required proto")

    source = root / "tests/native-storage.tp"
    report = json.loads(run(compiler, source, "--explain-memory=json"))
    contracts = {f["name"]: f["memory_contract"] for f in report["functions"]}
    assert contracts["grow"]["storage_changes"] == [{"parameter": 0, "fields": [0], "effect": "reallocate"}]
    assert contracts["reset"]["storage_changes"] == [{"parameter": 0, "fields": [1], "effect": "release"}]
    # Also compile the original generic source as a user module. In the
    # prelude these calls are inlined and their effects belong to the caller.
    (Path(d) / "implementation.tp").write_bytes((root / "std/vec.tp").read_bytes())
    invalid.write_text(source.read_text().replace("from std.vec import", "from implementation import"))
    ordinary = json.loads(run(compiler, invalid, "--explain-memory=json"))
    append = next(f["memory_contract"] for f in ordinary["functions"] if f["name"].endswith("Vec[str].append"))
    assert {x["effect"] for x in append["storage_changes"]} == {"initialize", "reallocate"}
    if embedded:
        for _ in range(2):
            run(compiler, source, "--incremental", "-o", binary)
            assert sorted(run(binary).splitlines()) == ["1", "2", "3", "7"]
    run(compiler, source, "--emit-llvm", "-o", ir)
    ir.write_text(re.sub(r"(?m)^(define .*) \{$", r"\1 sanitize_address {", ir.read_text()))
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
        "-I" + str(root / "runtime/include"), "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    assert sorted(run(binary).splitlines()) == ["1", "2", "3", "7"]

    slots = """from alloc import Storage
from std.concurrent import Task, Executor

def resize(v: Storage[i32]) -> None:
    v.reallocate(4)

def read(v: Storage[i32]) -> i32:
    return v[0]

def main() -> None:
    v: auto = Storage[i32](1)
    """
    for code, diagnostic in (
        ("v.append(2)", "unknown Storage method"),
        ("v.reallocate(-1)", "negative"),
        ("v.initialize(2)\n    v.initialize(3)", "no uninitialized"),
        ("v.take()", "empty Storage"),
        ("print(v[0])", "initialized prefix"),
        ("v[0] = 3", "initialized prefix"),
        ("v.initialize(1)\n    v.take()\n    print(v[0])", "initialized prefix"),
        ("v.initialize(1)\n    v.release()\n    print(v[0])", "initialized prefix"),
        ("v.initialize(1)\n    v.reallocate(0)", "below initialized length"),
        ("v.initialize(1)\n    data: auto = v[:]\n    resize(v)\n    print(data[0])", "live aggregate"),
        ("v.initialize(1)\n    data: auto = v[:]\n    v.release()\n    print(data[0])", "live aggregate"),
        ("v.initialize(1)\n    e: auto = Executor(mode=\"thread\")\n    job: auto = Task(read, v, executor=e)\n    v.release()\n    job.join()", "live Task"),
    ):
        invalid.write_text(slots + code + "\n")
        run(compiler, invalid, "--check", error=diagnostic)

    no_alloc = """from alloc import Storage
@no_alloc
def fill(s: Storage[i32]) -> None:
    s.initialize(5)
"""
    invalid.write_text(no_alloc)
    run(compiler, invalid, "--check")
    invalid.write_text(no_alloc.replace("initialize", "reallocate"))
    run(compiler, invalid, "--check", error="@no_alloc")

    # Runtime checks are required even if a caller does not know the length.
    for code, diagnostic in (
        ("v.initialize(1)\n    v.initialize(2)", "no uninitialized"),
        ("v.initialize(1)\n    v.reallocate(0)", "below initialized length"),
        ("v.reallocate(9223372036854775807)", "capacity overflow"),
        ("v.take()", "empty Storage"),
        ("print(v[0])", "initialized prefix"),
    ):
        invalid.write_text("from alloc import Storage\n\ndef use(v: Storage[i32]) -> None:\n    " + code
                           + "\n\ndef main() -> None:\n    use(Storage[i32](1))\n")
        run(compiler, invalid, "--emit-llvm", "-o", ir)
        run(clang, "-O3", ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        run(binary, error=diagnostic)
