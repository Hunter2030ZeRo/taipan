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

def main() -> None:
    check(3.0, 4)
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="std math ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "math.ll", "program")]
    run(compiler, root / "examples/math.tp", "--check")
    source.write_text(program)
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"
    link = [ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(compiler, source, "--emit-llvm", "-o", ir)
    for level in ("-O0", "-O3"):
        run(clang, level, *link)
        assert run(binary) == "ok\n"

    for expr, error in (
        ("sqrt(4)", "unknown function"),
        ("std.math.missing(1)", "no member"),
        ("std.math.sin()", "sin"),
        ("std.math.log(1, 2, 3)", "log"),
        ('std.math.sqrt("4")', "numeric"),
    ):
        source.write_text(f"import std.math\n\ndef main() -> None:\n    print({expr})\n")
        run(compiler, source, "--check", error=error)

    for expr in ("m.floor(m.inf)", "m.ceil(m.nan)", "m.trunc(u64(9223372036854775808))"):
        source.write_text(f"import std.math as m\n\ndef main() -> None:\n    print({expr})\n")
        run(compiler, source, "--emit-llvm", "-o", ir)
        run(clang, "-O3", *link)
        run(binary, error="out of range")

    if embedded:
        # An import alone leaves the hosted math library out of the ELF.
        source.write_text("import std.math as m\n\ndef main() -> None:\n    assert(m.pi > 3.0)\n")
        run(compiler, source, "-o", binary)
        assert "libm.so" not in run("readelf", "-d", binary)
        source.write_text("import std.math as m\n\ndef main() -> None:\n    assert(m.sin(0.0) == 0.0)\n")
        run(compiler, source, "-o", binary)
        assert "libm.so" in run("readelf", "-d", binary)
