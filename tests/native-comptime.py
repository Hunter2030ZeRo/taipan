"""Check folded values against native Taipan and inspect the emitted specializations."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args):
    result = subprocess.run(args, capture_output=True, text=True, timeout=60)
    assert result.returncode == 0, (args, result.stderr)
    return result.stdout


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
    source.write_text(r"""from core.mem import size_of, align_of

struct Record[T, comptime N: i64]:
    flag: bool
    values: Array[T, N]
    tail: u8

def mix(n: i64) -> i64:
    total: i64 = 0
    for i in range(n):
        total = total + (i - 11) // 3 + (i - 11) % 3
    return total

def normalize(text: str) -> str:
    return text.strip().casefold()[::-1]

def narrow(x: f32) -> f32:
    return (x + 1.0) - x

proto Addable[R]:
    def add(self, other: R) -> Self

@follows(Addable[Counter])
struct Counter:
    n: i64
    def add(self, other: Counter) -> Self:
        return Counter(self.n + other.n)
    def bump(self) -> None:
        self.n = self.n + 1

def combine[T: Addable[T]](a: T, b: T) -> T:
    return a.add(b)

def advance(n: i64) -> i64:
    current: auto = Counter(n)
    saved: auto = current
    current.bump()
    return combine(saved, current).n

enum Report[T]:
    Row(label: str, value: T)
    Empty

def parse_report(text: str) -> Report[i64]:
    fields: auto = text.split("::")
    if len(fields) == 2:
        return Report.Row(fields[0], int(fields[1]))
    return Report.Empty

def render(report: Report[i64]) -> str:
    match report:
        case Report.Row(label, value):
            return label + "=" + str(value)
        case Report.Empty:
            return "empty"

def unpack(text: str) -> str:
    lines: auto = text.splitlines()
    words: auto = lines[0].rsplit(maxsplit=1)
    return "|".join(words) + ":" + lines[-1]

def main() -> None:
    comptime answer: auto = mix(64)
    comptime size: auto = size_of[Record[i32, 2]]()
    comptime alignment: auto = align_of[Record[i32, 2]]()
    comptime data: Array[u8, 3] = [2, 4, 255]
    comptime text: str = normalize("  Straße\0가  ")
    comptime rounded: f32 = narrow(16777216.0)
    comptime inf: f64 = 1.0 / 0.0
    comptime nan: f64 = 0.0 / 0.0
    comptime negative_zero: f64 = -0.0
    comptime result: i64 = advance(20)
    assert(size == size_of[Record[i32, 2]]())
    assert(alignment == align_of[Record[i32, 2]]())
    assert(mix(64) == answer)
    assert(text == normalize("  Straße\0가  "))
    assert(rounded == 0.0 and rounded == narrow(16777216.0))
    assert(inf > 0.0 and 1.0 / negative_zero == -inf)
    assert(nan != nan)
    assert(result == 41 and result == advance(20))
    print(answer)
    print(data[-1])
    print(size)
    print(alignment)
    print(text)
    comptime report: Report[i64] = parse_report("한\0글::42")
    comptime tokens: Vec[str] = "a::🙂::::\0".split("::")
    comptime packed: str = unpack("  하나  둘  셋  \r\nend\0")
    comptime caption: str = render(report)
    assert(render(parse_report("한\0글::42")) == caption)
    assert(unpack("  하나  둘  셋  \r\nend\0") == packed)
    match report:
        case Report.Row(label, value):
            assert(label == "한\0글" and value == 42)
        case Report.Empty:
            assert(False)
    print(caption)
    print("-".join(tokens))
    print(packed)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    for name in ("mix", "normalize", "narrow", "advance", "parse_report", "render", "unpack"):
        assert len(re.findall(rf"call .*@{name}\(", code)) == 1, name
    reference = sum((i - 11) // 3 + (i - 11) % 3 for i in range(64))
    for optimization in ("-O0", "-O3"):
        run(clang, optimization, ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == (
            f"{reference}\n255\n16\n4\n가\x00essarts\n"
            "한\x00글=42\na-🙂--\x00\n  하나  둘|셋:end\x00\n"
        )

    # This unit never needs to split at runtime. A Vec read creates owned
    # storage from folded fields, including empty fields and embedded NULs.
    source.write_text(r"""comptime Words: Vec[str] = "가::🙂::::\0".split("::")
comptime Backwards: Slice[str] = Words[::-1]
comptime Joined: str = "|".join(Backwards)
comptime Empty: Vec[str] = "".splitlines()

def main() -> None:
    print(len(Empty))
    print(len(Words))
    print(Words[-1])
    print(Joined)
    print("|".join(Backwards))
    for word in Words:
        print(word)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "__taipan_str_split" not in code and "__taipan_str_rsplit" not in code
    run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "0\n4\n\x00\n\x00||🙂|가\n\x00||🙂|가\n가\n🙂\n\n\x00\n"
