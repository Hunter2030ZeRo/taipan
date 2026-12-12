"""Vec growth, aliases, iteration, managed elements and task/capture lifetimes."""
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


with tempfile.TemporaryDirectory(prefix="vector space ", dir=work) as d:
    binary, ir, invalid = [Path(d) / name for name in ("main", "vec.ll", "bad.tp")]
    source = root / "tests/native-vector.tp"
    run(compiler, source, "--check")
    run(compiler, source, "--emit-llvm", "-o", ir)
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

def last(xs: Vec[i32]) -> i32:
    return xs[-1]

def change(xs: Vec[i32]) -> None:
    xs[-1] = 3

def ident(xs: Vec[i32]) -> Vec[i32]:
    return xs

def main() -> None:
    v: auto = Vec[i32]()
    v.append(2)
'''
    for code, message in (
        ("v.append(True)", "expected i32"),
        ("v.append(1, 2)", "argument count"),
        ("v.pop(0)", "argument count"),
        ("v[False] = 4", "index"),
        ("alias: auto = v\n    alias.append(1)", "read-only"),
        ("alias: auto = v\n    v.pop()\n    print(alias[0])", "live read"),
        ("for x in v:\n        v.append(x)", "live read"),
        ("a: auto = lambda: v.pop()\n    print(a())", "read-only"),
        ("a: auto = lambda: v[0]\n    v[0] = 4\n    print(a())", "live read"),
        ("a: auto = lambda: v\n    print(a()[0])", "borrowed"),
        ("x: auto = Vec[Buffer]()", "Vec elements"),
        ("x: auto = Vec[Vec[i64]]()", "Vec elements"),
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
        ("v[usize(18446744073709551615)] = 1", "Vec index out of bounds"),
        ("v.pop()\n    v.pop()", "pop from empty Vec"),
    ):
        invalid.write_text(prefix + "    " + code + "\n")
        run(compiler, invalid, "--emit-object", "-o", Path(d) / "bad.o")
        run(clang, Path(d) / "bad.o", runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        run(binary, error=message)
