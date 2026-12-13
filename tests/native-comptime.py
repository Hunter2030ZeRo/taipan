"""Check folded values against native Taipan and inspect the emitted specializations."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args):
    return subprocess.run(args, capture_output=True, check=True, text=True, timeout=60).stdout


with tempfile.TemporaryDirectory(prefix="comptime ", dir=work) as temporary:
    directory = Path(temporary)
    ir, binary = directory / "example.ll", directory / "example"
    example = root / "examples/comptime.tp"
    expected = "4\n300\n300\n300\n"
    run(compiler, example, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert len(re.findall(r'^define .*@"dot\[4\]"', code, re.M)) == 1
    assert len(re.findall(r'call i32 @"dot\[4\]"', code)) == 2
    assert "call i64 @square(" not in code and "call void @__taipan_assert(" not in code
    run(clang, "-O0", ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == expected
    if embedded:
        run(compiler, example, "--lto", "thin", "-o", binary)
        assert run(binary) == expected

    source = directory / "compare.tp"
    source.write_text("""from core.mem import size_of, align_of

struct Record[T, comptime N: i64]:
    flag: bool
    values: Array[T, N]
    tail: u8

def mix(n: i64) -> i64:
    total: i64 = 0
    for i in range(n):
        total = total + (i - 11) // 3 + (i - 11) % 3
    return total

def main() -> None:
    comptime answer: auto = mix(64)
    comptime size: auto = size_of[Record[i32, 2]]()
    comptime alignment: auto = align_of[Record[i32, 2]]()
    comptime data: Array[u8, 3] = [2, 4, 255]
    assert(size == size_of[Record[i32, 2]]())
    assert(alignment == align_of[Record[i32, 2]]())
    assert(mix(64) == answer)
    print(answer)
    print(data[-1])
    print(size)
    print(alignment)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    reference = sum((i - 11) // 3 + (i - 11) % 3 for i in range(64))
    for optimization in ("-O0", "-O3"):
        run(clang, optimization, ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == f"{reference}\n255\n16\n4\n"
