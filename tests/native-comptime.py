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

    source.write_text(r"""struct Point:
    x: i32
    y: i32

def table() -> Vec[Vec[i32]]:
    row: auto = Vec[i32]()
    row.append(3)
    rows: auto = Vec[Vec[i32]]()
    rows.append(row)
    rows.append(row)
    row[0] = 8
    saved: auto = rows[0]
    rows[0][-1] = 5
    rows[0].append(7)
    assert(saved[0] == 3 and rows[1][0] == 3)
    rows[1] = row
    rows.append(Vec[i32]())
    rows[-1].append(9)
    last: auto = rows.pop()
    rows[1].append(last.pop())
    rows.append(Vec[i32]())
    return rows

def points() -> Vec[Point]:
    result: auto = Vec[Point]()
    result.append(Point(2, 4))
    return result

def pairs() -> Vec[Array[u8, 2]]:
    result: auto = Vec[Array[u8, 2]]()
    result.append([1, 255])
    return result

comptime Table: Vec[Vec[i32]] = table()
comptime Reversed: Slice[Vec[i32]] = Table[::-1]
comptime Points: Vec[Point] = points()
comptime Pairs: Vec[Array[u8, 2]] = pairs()

def main() -> None:
    first: auto = Table
    second: auto = Table
    native: auto = table()
    first[0][0] = 99
    assert(second[0][0] == 5 and second[0][0] == native[0][0])
    assert(len(second[-1]) == 0 and second[1][0] == 8)
    print(sum(second[0]))
    print(second[1][-1])
    print(Points[0].y)
    print(Pairs[0][-1])
    print(Reversed[-1][1])
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    assert len(re.findall(r"call .*@table\(", ir.read_text())) == 1
    for optimization in ("-O0", "-O3"):
        run(clang, optimization, ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "12\n9\n4\n255\n7\n"

    # When only the scalar result escapes, vector storage stays in the evaluator.
    source.write_text(r"""comptime:
    rows: auto = Vec[Vec[i32]]()
    rows.append(Vec[i32]())
    rows[0].append(42)
    assert(sum(rows[0]) == 42)

comptime Answer: i32 = sum(Vec[i32](), start=42)
comptime Empty: Vec[Vec[u8]] = Vec[Vec[u8]]()
comptime:
    assert(len(Empty) == 0)
def main() -> None:
    print(Answer)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    assert "__taipan_vec_" not in ir.read_text()
    run(clang, "-O0", ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "42\n"

    # Stored bytes may contain embedded zeros and non-UTF-8 data. Reading a
    # folded owner twice must not share its writable storage.
    source.write_text(r"""from alloc import Box

struct Item:
    mark: u8
    id: i64

def make() -> Buffer:
    b: auto = Buffer(4)
    b.write(1, 255)
    b.write(2, 128)
    return b

def wrap[T](t: T) -> Box[T]:
    v: auto = Box[T](t)
    return v

def items() -> Vec[Box[Item]]:
    xs: auto = Vec[Box[Item]]()
    xs.append(Box[Item](Item(3, 99)))
    xs.append(wrap(Item(7, 1000)))
    *xs[1] = Item(21, 100)
    return xs

comptime Seed: auto = make()
comptime Wrapped: auto = wrap(42)
comptime Records: auto = items()
comptime View: Slice[Box[Item]] = Records[::-1]
comptime Byte: auto = Seed.read(1)
comptime Bytes: auto = Seed[::-1]
comptime Number: auto = *Wrapped
comptime Mark: auto = (*View[0]).mark

def main() -> None:
    print(Mark)
    print((*View[1]).id)
    print(Byte)
    print(Number)
    print(Seed.read(2))
    assert(Bytes[0] == 0 and Bytes[1] == 128 and Bytes[2] == 255)
    a: auto = Seed
    b: auto = Seed
    a.write(1, 5)
    assert(b.read(1) == 255 and a.read(1) == 5)
    x: auto = Wrapped
    *x = 5
    assert(*Wrapped == 42 and *x == 5)
    vals: auto = Records
    *vals[0] = Item(123, 98)
    print((*vals[0]).mark)
    print((*Records[0]).mark)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    for optimization in ("-O0", "-O3"):
        run(clang, optimization, ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "21\n99\n255\n42\n128\n123\n3\n"

    sequence = root / "examples/comptime-sequence.tp"
    run(compiler, sequence, "--emit-llvm", "-o", ir)
    for optimization in ("-O0", "-O3"):
        run(clang, optimization, ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
        assert run(binary) == "3\n42\n"

    # A projected write must be visible to the normal libmemprove pass too.
    source.write_text(sequence.read_text().split("def insert")[0] + """
def change() -> u32:
    xs: auto = Bag(Storage[Buffer](1))
    xs.push(Buffer(1))
    view: auto = xs.view()
    xs[0].write(0, 42)
    return view[0].read(0)
""")
    failed = subprocess.run([compiler, source, "--check"], capture_output=True, text=True, timeout=60)
    assert failed.returncode != 0 and "conflicts" in failed.stderr, failed.stderr

    # An arbitrary getter may compute a different index. Never discard writes
    # to a temporary or silently skip the user's code.
    source.write_text(source.read_text().replace("self.slots[i]", "self.slots[i + 0]")
                      .replace("    view: auto = xs.view()\n", "").replace("view[0]", "xs[0]"))
    failed = subprocess.run([compiler, source, "--check"], capture_output=True, text=True, timeout=60)
    assert failed.returncode != 0 and "store it back" in failed.stderr, failed.stderr

    storage = root / "examples/comptime-storage.tp"
    run(compiler, storage, "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary) == "42\n"

    source.write_text("""from alloc import Box

comptime:
    data: auto = Buffer(8)
    data.write(0, 42)
    cell: auto = Box[u32](data.read(0))
    assert(*cell == 42)

comptime Answer: i32 = *Box[i32](42)
def main() -> None:
    print(Answer)
""")
    run(compiler, source, "--emit-llvm", "-o", ir)
    code = ir.read_text()
    assert "__taipan_buffer_" not in code and "__taipan_alloc_" not in code
