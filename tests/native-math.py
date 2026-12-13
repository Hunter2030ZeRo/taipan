"""Check std.math through embedded linking and independently optimized LLVM IR."""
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


program = """import std.math as m
from std.math import sqrt as root, pi as half_turn

def sin(n: i64) -> i64:
    return n - 1

def sqrt(n: i64) -> i64:
    return n + 1

@no_alloc
def close(actual: f64, expected: f64) -> bool:
    return m.fabs(actual - expected) < 1e-12

@no_alloc
def check(x: f32, y: u32) -> None:
    length: f64 = m.hypot(x, y)
    assert(length == 5.0)
    assert(sqrt(9) == 10 and root(9) == 3.0 and m.sqrt(y) == 2.0)
    assert(close(m.cbrt(-27), -3.0))
    assert(m.pow(x, 2) == 9.0)
    assert(close(m.log(m.e), 1.0) and close(m.exp(1), m.e))
    assert(close(m.log(81, x), 4.0))
    assert(close(m.log2(32), 5.0) and close(m.log10(100), 2.0))
    assert(close(m.log1p(m.expm1(0.25)), 0.25))
    assert(m.tau == 2.0 * half_turn and m.pi == half_turn)
    assert(sin(4) == 3)
    assert(close(m.sin(m.pi / 2.0), 1.0) and close(m.cos(m.pi), -1.0))
    assert(close(m.tan(m.radians(45)), 1.0))
    assert(close(m.degrees(m.asin(1)), 90.0) and close(m.acos(-1), m.pi))
    assert(close(m.atan(1), m.pi / 4.0) and close(m.degrees(m.atan2(1, -1)), 135.0))
    assert(m.fmod(-7, 4) == -3.0 and m.remainder(-7, 4) == 1.0)
    assert(m.copysign(1, -0.0) == -1.0)
    assert(m.floor(-2.75) == -3 and m.ceil(-2.75) == -2 and m.trunc(-2.75) == -2)
    big: i64 = 9007199254740993
    exact: i64 = m.floor(big)
    assert(exact == big and m.ceil(big) == big and m.trunc(big) == big)
    assert(m.sqrt(u64(18446744073709551615)) == 4294967296.0)
    assert(m.isfinite(x) and not m.isfinite(m.inf) and not m.isfinite(m.nan))
    assert(m.isinf(-m.inf) and not m.isinf(m.nan) and m.isnan(m.nan))
    assert(m.isnan(m.sqrt(-1.0)) and m.log(0.0) == -m.inf)
    assert(m.exp2(10) == 1024.0)
    assert(m.isclose(m.asinh(m.sinh(x)), x))
    assert(m.isclose(m.acosh(m.cosh(x)), x))
    assert(m.isclose(m.atanh(m.tanh(0.5)), 0.5))
    assert(m.isclose(m.erf(x) + m.erfc(x), 1))
    assert(m.nextafter(1, 2) > 1 and m.nextafter(1, 0) < 1)
    assert(m.isclose(0.1 + 0.2, 0.3) and not m.isclose(1, 2))
    assert(m.isclose(0, 0.125, abs_tol=0.125))
    assert(m.isclose(x, y, rel_tol=0.25))
    assert(not m.isclose(1, 1.00000000001, abs_tol=0, rel_tol=0.0))
    assert(m.isclose(m.inf, m.inf) and not m.isclose(m.inf, -m.inf))
    assert(not m.isclose(m.nan, m.nan) and not m.isclose(m.inf, 1, rel_tol=1.0))

def main() -> None:
    check(3.0, 4)
    print("ok")
"""

statistics = """import std.statistics as stats
from std.statistics import mean
from std.math import isclose, isnan, inf, nan

def qsort() -> i64:
    return 12

def sqrtl(x: f64) -> f64:
    return x + 5.0

@no_alloc
def spread(xs: Slice[i32]) -> f64:
    assert(mean(xs) == 5.0)
    assert(stats.pvariance(xs) == 4.0)
    assert(isclose(stats.variance(xs), 32.0 / 7.0))
    assert(isclose(stats.stdev(xs), 2.138089935299395))
    return stats.pstdev(xs)

@no_alloc
def vector_mean(xs: Vec[f32]) -> f64:
    return mean(xs)

def main() -> None:
    data: Array[i32, 8] = [2, 4, 4, 4, 5, 5, 7, 9]
    assert(qsort() == 12 and sqrtl(3.0) == 8.0)
    assert(spread(data[::-1]) == 2.0)
    assert(stats.median(data) == 4.5)
    assert(stats.median(data[::-2]) == 4.5)
    assert(data[0] == 2 and data[7] == 9)
    assert(stats.median([3, 1, 2]) == 2.0)
    assert(mean([1, 2]) == 1.5 and stats.pvariance([9]) == 0.0)
    assert(isclose(mean([1e25, 1.0, -1e25]), 1.0 / 3.0))
    assert(mean([inf, 1.0]) == inf)
    assert(isnan(mean([inf, -inf])) and isnan(stats.median([1.0, nan, 2.0])))
    assert(isnan(stats.variance([inf, 0.0])))
    large: Array[u64, 2] = [18446744073709551615, 18446744073709551614]
    assert(stats.pvariance(large) == 0.25)
    values: auto = Vec[f32]()
    values.append(4.5)
    values.append(2.5)
    values.append(3.5)
    assert(stats.median(values) == 3.5 and values[0] == 4.5)
    assert(vector_mean(values) == 3.5 and stats.variance(values) == 1.0)
    assert(mean(values[::2]) == 4.0)
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="std math ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "math.ll", "program")]
    run(compiler, root / "examples/math.tp", "--check")
    run(compiler, root / "examples/statistics.tp", "--check")
    link = [ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    for text in (program, statistics):
        source.write_text(text)
        if embedded:
            for lto in ("off", "thin"):
                run(compiler, source, "--lto", lto, "-o", binary)
                assert run(binary) == "ok\n"
        run(compiler, source, "--emit-llvm", "-o", ir)
        for level in ("-O0", "-O3"):
            run(clang, level, *link)
            assert run(binary) == "ok\n"

    # Instrument the statistics implementation as well as the generated IR.
    source.write_text(statistics)
    run(compiler, source, "--emit-llvm", "-o", ir)
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I", root / "runtime/include", *sorted((root / "runtime/src").glob("statistics*.c")), *link)
    assert run(binary) == "ok\n"

    for expr, error in (
        ("sqrt(4)", "unknown function"),
        ("std.math.missing(1)", "no member"),
        ("std.math.sin()", "sin"),
        ("std.math.isclose(0, 1, 0.5)", "rel_tol"),
        ("std.math.isclose(0, 1, rel_tol=-1)", "nonnegative"),
        ("std.math.isclose(0, 1, abs_tol=-0.5)", "nonnegative"),
        ("std.math.isclose(0, 1, abs_tol=0, abs_tol=1)", "duplicate"),
        ("std.math.isclose(0, 1, relative=0)", "rel_tol"),
        ("std.math.log(1, 2, 3)", "log"),
        ('std.math.sqrt("4")', "numeric"),
    ):
        source.write_text(f"import std.math\n\ndef main() -> None:\n    print({expr})\n")
        run(compiler, source, "--check", error=error)

    source.write_text("from std.statistics import median\n@no_alloc\ndef f(xs: Slice[i32]) -> f64:\n    return median(xs)\n")
    run(compiler, source, "--check", error="@no_alloc function may allocate")
    for code, error in (
        ("import std.statistics as s\ndef main() -> None:\n    xs: auto = Vec[i32]()\n    print(s.mean(xs))", "non-empty"),
        ("import std.statistics as s\ndef main() -> None:\n    xs: auto = Vec[i32]()\n    xs.append(1)\n    print(s.stdev(xs))", "at least two"),
        ("from std.math import isclose\ndef f(t: f64) -> bool:\n    return isclose(1, 1, abs_tol=t)\ndef main() -> None:\n    print(f(-1.0))", "nonnegative"),
    ):
        source.write_text(code + "\n")
        run(compiler, source, "--emit-llvm", "-o", ir)
        run(clang, "-O3", *link)
        run(binary, error=error)

    for expr in ("m.floor(m.inf)", "m.ceil(m.nan)", "m.trunc(u64(9223372036854775808))"):
        source.write_text(f"import std.math as m\n\ndef main() -> None:\n    print({expr})\n")
        run(compiler, source, "--emit-llvm", "-o", ir)
        run(clang, "-O3", *link)
        run(binary, error="out of range")

    if embedded:
        source.write_text("from std.statistics import mean\n\ndef main() -> None:\n    assert(mean([1, 5]) == 3.0)\n")
        run(compiler, source, "-o", binary)
        assert "libm.so" not in run("readelf", "-d", binary)
        symbols = run("readelf", "-Ws", binary)
        assert "qsort" not in symbols and "malloc" not in symbols
        # An import alone leaves the hosted math library out of the ELF.
        source.write_text("import std.math as m\n\ndef main() -> None:\n    assert(m.pi > 3.0)\n")
        run(compiler, source, "-o", binary)
        assert "libm.so" not in run("readelf", "-d", binary)
        source.write_text("import std.math as m\n\ndef main() -> None:\n    assert(m.sin(0.0) == 0.0)\n")
        run(compiler, source, "-o", binary)
        assert "libm.so" in run("readelf", "-d", binary)
