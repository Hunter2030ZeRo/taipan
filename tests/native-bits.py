"""Check fixed-width bit operations against independent Python integer operations."""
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


program = """import std.bits as b
from std.bits import reverse_bits as reverse, rotate_left

"""
calls = []
for kind in ("i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "isize", "usize"):
    width = 64 if kind.endswith("size") else int(kind[1:])
    mask = (1 << width) - 1
    program += f"""@no_alloc
def check_{kind}(x: {kind}, n: i8, ones: i64, leading: i64, trailing: i64, rev: {kind}, swapped: {kind}, rotated: {kind}) -> None:
    assert(b.count_ones(x) == ones)
    assert(b.leading_zeros(x) == leading)
    assert(b.trailing_zeros(x) == trailing)
    assert(reverse(x) == rev)
    assert(b.swap_bytes(x) == swapped)
    y: auto = rotate_left(x, n)
    assert(y == rotated and b.rotate_right(y, n) == x)

"""

    def as_typed(bits):
        return bits - (1 << width) if kind.startswith("i") and bits >> (width - 1) else bits

    for value, n in ((0, 0), (mask, width), (1, -1), (1 << (width - 1), 5),
                     (0x23456789abcdef21 & mask, width + 3)):
        leading = width - value.bit_length()
        trailing = (value & -value).bit_length() - 1 if value else width
        rev = int(f"{value:0{width}b}"[::-1], 2)
        swapped = int.from_bytes(value.to_bytes(width // 8, "little"), "big")
        k = n % width
        rotated = ((value << k) | (value >> (width - k))) & mask
        args = [as_typed(value), n, value.bit_count(), leading, trailing,
                as_typed(rev), as_typed(swapped), as_typed(rotated)]
        calls.append(f"    check_{kind}({', '.join(map(str, args))})")

program += """def main() -> None:
    a: u8 = b.swap_bytes(254)
    assert(a == 254)
    high: u64 = 18446744073709551615
    assert(b.rotate_right(u8(1), high) == 2)
    assert(rotate_left(u32(1), usize(32)) == 1)
    assert(b.count_ones(-1) == 64)
""" + "\n".join(calls) + '\n    print("ok")\n'

with tempfile.TemporaryDirectory(prefix="bits ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "bits.ll", "program")]
    run(compiler, root / "examples/bits.tp", "--check")
    source.write_text(program)
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    for intrinsic in ("ctpop", "ctlz", "cttz", "bitreverse", "bswap", "fshl", "fshr"):
        assert f"@llvm.{intrinsic}.i32(" in code, intrinsic
    assert "@llvm.bswap.i8(" not in code and "__taipan_bits" not in code
    for level in ("-O0", "-O3"):
        run(clang, level, ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "ok\n"
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            assert run(binary) == "ok\n"

    for expr, error in (
        ("reverse_bits(1)", "unknown function"),
        ("b.leading_zeros(False)", "integer"),
        ("b.count_ones(1.0)", "integer"),
        ("b.swap_bytes('a')", "integer"),
        ("b.rotate_right(4, True)", "integer"),
        ("b.trailing_zeros()", "argument count"),
        ("b.rotate_left(1)", "argument count"),
        ("b.rotate_right(1, 2, 3)", "argument count"),
        ("u8(1) << b.leading_zeros(u8(0))", "shift count"),
        ("i8(b.reverse_bits(u8(1)))", "overflow"),
    ):
        source.write_text(f"import std.bits as b\ndef main() -> None:\n    print({expr})\n")
        run(compiler, source, "--check", error=error)
