"""Exercise array snapshots, projections, loops and checked indices through LLVM/ELF."""
from pathlib import Path
import resource
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None, small_stack=False):
    def limits():
        if small_stack:
            resource.setrlimit(resource.RLIMIT_STACK, (1024 * 1024, 1024 * 1024))
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True,
                            timeout=60, preexec_fn=limits if small_stack else None)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="array space ", dir=work) as temporary:
    directory = Path(temporary)
    source = root / "tests/native-array.tp"
    binary, ir, obj = [directory / name for name in ("program", "module.ll", "module.o")]
    expected = "make\nrhs\nindex\nmake\nmake\narrays passed\n"
    run(compiler, source, "--check")
    report = run(compiler, source, "--explain-memory").stdout
    assert "array aggregate" in report and "binding: mutable" in report
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary, small_stack=True).stdout == expected
    for flag, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, source, flag, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, runtime, "-licuuc", "-licudata", "-o", binary)
            assert run(binary, small_stack=True).stdout == expected
    # Instrument both emitted code and its runtime, including the shared index normalizer.
    runtime_sources = sorted((root / "runtime/src").glob("*.c"))
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *runtime_sources, "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
        "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary).stdout == expected

    failures = []
    for prefix in ("i", "u"):
        for width in (8, 16, 32, 64):
            name = f"{prefix}{width}"
            arguments = ["3", str((1 << (width - (prefix == 'i'))) - 1)]
            if prefix == "i":
                arguments += ["-4", str(-(1 << (width - 1)))]
            for argument in arguments:
                failures.append((f"def bad(index: {name}) -> i32:\n    a: Array[i32, 3] = [1, 2, 3]\n    return a[index]\n", f"bad({argument})"))
    failures += [("def bad(index: i64) -> i32:\n    a: Array[i32, 0] = []\n    return a[index]\n", "bad(0)"),
                 ("def bad(index: i64) -> i32:\n    a: Array[i32, 1] = [1]\n    a[index] = 7\n    return 0\n", "bad(1)")]
    for declaration, expression in failures:
        case = directory / "bad.tp"
        case.write_text(declaration + "\ndef main() -> None:\n    print(" + expression + ")\n")
        run(compiler, case, "--emit-llvm", "-o", ir)
        run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-o", binary)
        result = run(binary, failure=True, contains="array error: index out of bounds at source byte")
        assert result.returncode == 1
    # Nested assignment validates the outer index before evaluating the next index.
    case.write_text('def next() -> i64:\n    print("unexpected")\n    return 0\n'
                    'def bad(i: i64) -> None:\n    a: Array[Array[i32, 1], 1] = [[1]]\n    a[i][next()] = 3\n'
                    'def main() -> None:\n    bad(1)\n')
    run(compiler, case, "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-o", binary)
    assert "unexpected" not in run(binary, failure=True, contains="array error").stdout
    print(f"array snapshots, nested writes, loops, O0/O3, ASan/UBSan and {len(failures)} dynamic failures passed")
