"""Check slice values/lifetimes through native output and Python normalization parity."""
from pathlib import Path
import itertools
import random
import resource
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None, small_stack=False, input=None):
    def limits():
        resource.setrlimit(resource.RLIMIT_STACK, (1024 * 1024, 1024 * 1024))
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, input=input,
                            timeout=90, preexec_fn=limits if small_stack else None)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="slice space ", dir=work) as temporary:
    directory = Path(temporary)
    source = root / "tests/native-slice.tp"
    binary, ir, obj = [directory / name for name in ("program", "module.ll", "module.o")]
    expected = "make\nbound\nslices passed\n"
    run(compiler, source, "--check")
    report = run(compiler, source, "--explain-memory").stdout
    assert "read-only Slice view" in report and "Slice return borrows parameter(s): 0 1" in report
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary, small_stack=True).stdout == expected
    for flag, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, source, flag, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, runtime, "-licuuc", "-licudata", "-o", binary)
            assert run(binary, small_stack=True).stdout == expected
    runtime_sources = sorted((root / "runtime/src").glob("*.c"))
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *runtime_sources, "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
        "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary).stdout == expected

    failures = []
    for prefix, width in itertools.product(("i", "u"), (8, 16, 32, 64)):
        name = f"{prefix}{width}"
        arguments = ["2", str((1 << (width - (prefix == 'i'))) - 1)]
        if prefix == "i":
            arguments += ["-3", str(-(1 << (width - 1)))]
        for argument in arguments:
            failures.append((f"def bad(s: Slice[i32], i: {name}) -> i32:\n    return s[i]\n", f"print(bad(a[:], {argument}))", "index out of bounds"))
    failures += [("def bad(s: Slice[i32], step: i64) -> None:\n    s[::step]\n", "bad(a[:], 0)", "step must not be zero"),
                 ("def bad(s: Slice[i32], i: i64) -> i32:\n    return s[2:][i]\n", "print(bad(a[:], 0))", "index out of bounds")]
    case = directory / "bad.tp"
    for declaration, expression, message in failures:
        case.write_text(declaration + "\ndef main() -> None:\n    a: Array[i32, 2] = [1, 2]\n    " + expression + "\n")
        run(compiler, case, "--emit-llvm", "-o", ir)
        run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-o", binary)
        result = run(binary, failure=True, contains="Taipan slice error: " + message + " at source byte")
        assert result.returncode == 1

    # Check generated LLVM views and composed negative strides against Python.
    rng = random.Random(27)
    expressions = [slice(None, None, -1), slice(-100, 100), slice(None, -1, -1), slice(None, None, -(1 << 63))]
    expressions += [slice(rng.choice([None, rng.randrange(-10, 11)]), rng.choice([None, rng.randrange(-10, 11)]), rng.choice([None, -3, -2, -1, 1, 2, 3])) for _ in range(160)]
    body = ["a: Array[i32, 6] = [0, 1, 2, 3, 4, 5]"]
    for i, selection in enumerate(expressions):
        fields = ["" if value is None else str(value) for value in (selection.start, selection.stop, selection.step)]
        spelling = ":".join(fields)
        expected_values = list(range(6))[selection]
        body += [f"s{i}: auto = a[{spelling}]", f"assert(len(s{i}) == {len(expected_values)})"]
        for j, value in enumerate(expected_values):
            body += [f"assert(s{i}[{j}] == {value})"]
        body += [f"r{i}: auto = s{i}[::-1]", f"assert(len(r{i}) == {len(expected_values)})"]
        for j, value in enumerate(reversed(expected_values)):
            body += [f"assert(r{i}[{j}] == {value})"]
    case.write_text("def main() -> None:\n" + "".join("    " + line + "\n" for line in body))
    run(compiler, case, "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-o", binary)
    run(binary)

    # Sanitized C helper differential covers extreme i64 bounds without allocating
    # impossibly large native arrays. The Python standard library is the oracle.
    driver = directory / "normalization.c"
    driver.write_text('#include <stdio.h>\n#include <inttypes.h>\n#include "taipan/support/slice.h"\n'
                      'int main(void) { int64_t n,a,b,s; unsigned f; taipan_slice_bounds r;\n'
                      'while (scanf("%" SCNd64 " %" SCNd64 " %" SCNd64 " %" SCNd64 " %u", &n,&a,&b,&s,&f)==5) {\n'
                      'if (!taipan_slice_normalize(&r,n,a,b,s,f)) return 2;\n'
                      'printf("%" PRId64 " %" PRId64 " %" PRId64 "\\n",r.start,r.length,r.step); } return 0; }\n')
    run(clang, "-O1", "-fsanitize=address,undefined", driver, "-I" + str(root / "frontend/include"), "-o", binary)
    extremes = [-(1 << 63), -(1 << 63) + 1, -100, -1, 0, 1, 100, (1 << 63) - 1]
    cases = list(itertools.product([0, 1, 6, (1 << 63) - 1], extremes, extremes, [x for x in extremes if x], range(4)))
    cases += [(rng.randrange(10000), rng.randrange(-10000, 10000), rng.randrange(-10000, 10000), rng.choice([-9, -1, 1, 7]), rng.randrange(4)) for _ in range(10000)]
    result = run(binary, input="".join(f"{n} {a} {b} {s} {f}\n" for n, a, b, s, f in cases))
    actual = [tuple(map(int, line.split())) for line in result.stdout.splitlines()]
    assert len(actual) == len(cases)
    for inputs, observed in zip(cases, actual):
        n, a, b, step, flags = inputs
        start, stop, stride = slice(a if flags & 1 else None, b if flags & 2 else None, step).indices(n)
        count = len(range(start, stop, stride))
        expected_bounds = (start if count else 0, count, stride if count > 1 else 0)
        assert observed == expected_bounds, (inputs, observed, expected_bounds)
    print(f"slice snapshots, borrowed returns, O0/O3, ASan/UBSan, {len(failures)} dynamic failures, {len(expressions)} LLVM views and {len(cases)} Python normalization cases passed")
