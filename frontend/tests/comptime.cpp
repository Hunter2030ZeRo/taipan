#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/tools.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
void reject(std::string_view source, std::string_view message) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        if (error.kind != DiagnosticKind::Internal && error.span.start < error.span.end &&
            error.span.end <= source.size() && std::string_view(error.what()).find(message) != std::string_view::npos) return;
        throw std::runtime_error(std::string("unexpected comptime diagnostic: ") + error.what());
    }
    throw std::runtime_error("accepted invalid comptime source: " + std::string(source));
}
}

int main() {
    try {
        const std::string source = R"(from core.mem import size_of, align_of

struct Vector[T, comptime N: i64]:
    data: Array[T, N]

struct Pair:
    a: i32
    b: i32

def factorial(n: i64) -> i64:
    if n < 2:
        return 1
    return n * factorial(n - 1)

def points(n: i32) -> Pair:
    values: Array[i32, 3] = [n, n + 1, n + 2]
    p: auto = Pair(b=0, a=0)
    for x in values:
        p.a = p.a + x
    values[0] = 42
    p.b = values[-3]
    return p

comptime Width: i64 = factorial(3)
comptime:
    assert(Width == 6)
    assert(8 == size_of[Pair]())
    assert(align_of[Pair]() == 4)
    assert(2 == -7 % 3 and -7 // 3 == -3)
    assert(ord('가') == 44032)
    assert(not bool() and int() == 0)
    assert(not bool(None) and bool([1]))
    assert((u8(128) >> 7) == 1)
    assert((i8(-2) >> 1) == -1)
    assert(True or factorial(100) == 0)
    i: i64 = 0
    while i < 5:
        i = i + 1
    assert(i == 5)
    total: i64 = 0
    for j in range(6, 0, -2):
        if j == 4:
            continue
        total = total + j
    else:
        total = total + 1
    assert(total == 9)

def check() -> i32:
    comptime pair: auto = points(3)
    comptime vector: Vector[i32, 2] = Vector([12, 42])
    comptime inferred: auto = Vector([1, 2, 3])
    comptime:
        assert(vector.data[0] == pair.a)
        assert(len(inferred.data) == 3)
    comptime narrow: u8 = 255
    comptime empty: Array[i32, 0] = []
    comptime:
        assert(pair.a == 12 and pair.b == 42)
        assert(len(empty) == 0)
    a: Array[i32, Width] = [1, 2, 3, 4, 5, 6]
    return i32(narrow) + a[0] + pair.b + vector.data[-1]
)";
        (void)analyze_source(source);
        const auto formatted = format_source(source);
        (void)analyze_source(formatted);
        if (format_source(formatted) != formatted) throw std::runtime_error("unstable comptime formatting");
        (void)analyze_source(R"(def count[T, comptime N: i64](xs: Array[T, N]) -> i64:
    return N

def captured() -> i64:
    comptime empty: Array[i32, 0] = []
    comptime bias: i64 = 30
    add: auto = lambda x: x + bias
    return add(count(empty))
)");
#if TAIPAN_COMPTIME_ICU
        (void)analyze_source(R"tp(def banner(text: str, n: i64) -> str:
    return (text.strip().upper() + "!") * n

comptime label: str = banner("  가\0ß🙂  ", 2)
comptime:
    assert(label == "가\0SS🙂!가\0SS🙂!" and len(label) == 12)
    assert(label[-2] == "🙂" and label[4::-2] == "🙂S가")
    assert(label.find("🙂") == 4 and label.count("\0") == 2)
    assert(label.replace("SS", "s", 1) == "가\0s🙂!가\0SS🙂!")
    assert("Straße".casefold() == "strasse" and "가".isalpha())
    assert(".".join("  가　나\t다  ".split()) == "가.나.다")
    assert(".".join("  a  b  ".split(maxsplit=0)) == "a  b  ")
    assert(".".join("  a  b  ".rsplit(None, 0)) == "  a  b")
    assert(".".join("  a  b  c  ".rsplit(maxsplit=1)) == "  a  b.c")
    assert(len(" \t\r\n".split()) == 0)
)tp");
#else
        reject("comptime x: str = \"가\".upper()\n", "ICU");
        reject("comptime x: auto = \"a b\".split()\n", "ICU");
#endif
        (void)analyze_source(R"tp(enum Entry[T]:
    Item(number: T, label: str)
    Failure(code: i32)
    Missing

enum Packet:
    Data(entry: Entry[i64])
    End

struct Cursor:
    index: i64
    def next(self) -> Packet:
        self.index = self.index + 1
        return Packet.Data(Entry.Item(self.index, "ok"))

def describe(packet: Packet) -> str:
    match packet:
        case Packet.Data(entry):
            match entry:
                case Entry.Item(number, label):
                    return label + str(number)
                case Entry.Failure(code):
                    return str(code)
                case Entry.Missing:
                    return "missing"
        case Packet.End:
            return "end"

def read(value: Optional[i64]) -> Result[i64, str]:
    match value:
        case None:
            return Result.Err("missing")
        case n:
            return Result.Ok(n + 1)

def format_result(result: Result[i64, str]) -> str:
    match result:
        case Result.Ok(n):
            return str(n)
        case Result.Err(message):
            return message

comptime Envelope: Packet = Packet.Data(Entry[i64].Item(42, "id="))
comptime:
    assert(describe(Envelope) == "id=42" and describe(Packet.End) == "end")
    assert(describe(Packet.Data(Entry.Failure(-7))) == "-7")
    assert(describe(Packet.Data(Entry.Missing)) == "missing")
    assert(format_result(read(None)) == "missing" and format_result(read(41)) == "42")
    cursor: auto = Cursor(0)
    match cursor.next():
        case Packet.Data(payload):
            assert(cursor.index == 1)
            match payload:
                case Entry.Item(n, _):
                    assert(n == 1)
                case _:
                    assert(False)
        case _:
            assert(False)
    assert(cursor.index == 1)
    n: i64 = 0
    for i in range(5):
        match i < 2:
            case True:
                continue
            case False:
                n = n + i
                break
    assert(n == 2)
    match None:
        case None:
            assert(True)

def selected() -> str:
    comptime item: Entry[i64] = Entry.Item(3, "local")
    comptime name: str = describe(Packet.Data(item))
    return name
)tp");
        (void)analyze_source(R"tp(def total_size(text: str) -> i64:
    parts: Vec[str] = text.split(sep="::")
    count: i64 = 0
    for word in parts:
        count = count + len(word)
    return count

comptime Parts: Vec[str] = "가\0::🙂::::".split("::")
comptime:
    assert(len(Parts) == 4 and Parts[-3] == "🙂" and Parts[-1] == "")
    assert("|".join(Parts) == "가\0|🙂||")
    assert(".".join(Parts[::-2]) == ".🙂")
    words: auto = Vec[str]()
    words.append("left")
    words.append("right")
    words[0] = "new"
    assert(words.pop() == "right" and "".join(words) == "new")
    assert(total_size("가\0::🙂::::") == 3)
    assert(".".join("".split(",")) == "" and len("".split(",")) == 1)
    assert(".".join("a,b,c".split(maxsplit=1, sep=",")) == "a.b,c")
    assert(".".join("a,b,c".rsplit(sep=",", maxsplit=1)) == "a,b.c")
    assert(".".join("aaa".rsplit("aa")) == "a.")
    assert(".".join("a,b".rsplit(",", 0)) == "a,b")
    assert(".".join("a\0b\0".split("\0", -1)) == "a.b.")
    assert(".".join("가🙂b🙂".split("🙂")) == "가.b.")
    assert(len("".splitlines()) == 0 and "".join("".splitlines()) == "")
    assert("|".join("x\r\n\r\ny\n".splitlines()) == "x||y")
    assert("|".join("x\r\ny\n".splitlines(keepends=True)) == "x\r\n|y\n")
)tp");
        (void)analyze_source(R"tp(def singleton[T](value: T) -> Vec[T]:
    result: auto = Vec[T]()
    result.append(value)
    return result

comptime:
    values: Vec[i32] = singleton[i32](5)
    values.append(-3)
    values.append(8)
    assert(sum(values[::-1], start=2) == 12)
    assert(min(values) == -3 and max(values[1:]) == 8)
    assert(1 + singleton(i32(10))[0] == 11)
    assert(1 + sum(singleton[i32](10)) == 11)
    assert(sum(Vec[u8]()) == 0)
    assert(all(Vec[bool]()) and not any(Vec[bool]()))
    flags: auto = singleton(True)
    flags.append(False)
    assert(any(flags) and not all(flags))
    letters: auto = singleton('가')
    letters.append('a')
    assert(min(letters) == 'a' and letters.pop() == 'a')
    grades: auto = singleton[f32](1.25)
    grades.append(2.5)
    assert(sum(grades) == 3.75)
    layers: auto = Vec[Vec[Vec[i32]]]()
    layers.append(Vec[Vec[i32]]())
    layers[-1].append(values)
    layers[0][0][1] = 4
    assert(layers[-1][-1].pop() == 8)
    total: i32 = 0
    for row in layers[0][::-1]:
        for n in row:
            total = total + n
    assert(total == 9 and values[1] == -3)
    words: auto = Vec[Vec[str]]()
    words.append("a:b".split(":"))
    copy: auto = words[0]
    words[0].append("c")
    assert("-".join(copy) == "a-b" and "".join(words.pop()) == "abc")
)tp");
        (void)analyze_source(R"tp(def halfway(x: f64, y: f64) -> f64:
    return (x + y) / 2.0

comptime:
    assert("!가!".strip("!") == "가" and (2 * "x").isascii())
    assert(chr(0) == "\0" and char("가") == '가' and ord("🙂") == 128578)
    assert(str('가') + str(True) + str(None) == "가TrueNone")
    assert(float(" 2.5e1 ") == 25.0 and str(2.5) == "2.5" and int("ff", 16) == 255)
    assert(bool("0") and not bool("") and not bool(-0.0))
    assert(abs(-3.25) == 3.25 and min(1.5, 2) == 1.5 and max([1, 2.5]) == 2.5)
    assert(sum([1.25, 0.75], 0.5) == 2.5 and sum([], 0.25) == 0.25)
    assert(halfway(0.25, 0.75) == 1 / 2)
    assert(f64(f32(16777217.0)) == 16777216.0)
    assert(1.0 / -0.0 < 0.0)
    nan: f64 = 0.0 / 0.0
    assert(nan != nan and not (nan <= nan))
)tp");
        reject("def f() -> None:\n    comptime a: auto = [1, 2]\n    a[0] = 3\n", "cannot modify a comptime");
        reject("comptime:\n    assert(False)\n", "assertion failed");
        reject("comptime a: u8 = 255 + 1\n", "overflow");
        reject("comptime a: auto = 3 // 0\n", "zero");
        reject("comptime a: auto = 1 << 64\n", "shift");
        reject("comptime a: auto = [1, 2][2]\n", "bounds");
        reject("comptime a: bool = 1\n", "expected bool");
        reject("comptime a: auto = \"x\" * 10000000\n", "limit");
        reject("comptime a: auto = float(\"2x\")\n", "invalid numeric");
        reject("comptime a: auto = int(1.0 / 0.0)\n", "overflow");
        reject("comptime a: auto = ord(\"ab\")\n", "Unicode scalar");
        (void)analyze_source(R"tp(def check(flag: bool) -> Result[i64, str]:
    if flag:
        return Result.Ok(21)
    return Result.Err("err")

def test(flag: bool) -> Result[str, str]:
    n: i64 = try check(flag)
    return Result.Ok(str(n * 2))

def get(v: Optional[str]) -> str:
    if v is None:
        return "missing"
    return v

comptime No: Optional[str] = None
comptime Yes: Optional[str] = "yes"
comptime Ok: Result[str, str] = test(True)
comptime Err: Result[str, str] = test(False)
comptime:
    assert(get(Yes) == "yes" and get(No) == "missing")

def main() -> None:
    print(get(No))
    print(get(Yes))
    match Ok:
        case Result.Ok(n):
            print(n)
        case _:
            print("error")
    match Err:
        case Result.Err(reason):
            print(reason)
        case _:
            print("wrong")
)tp");
        (void)analyze_source(R"tp(comptime Maybe: Optional[i32] = 42
comptime:
    match Maybe:
        case None:
            assert(False)
        case x:
            assert(Maybe == x)
def main() -> None:
    match Maybe:
        case None:
            print("bad")
        case x:
            print(x)
)tp");
        const std::string choice = "enum Choice:\n    A(n: i64)\n    B\ncomptime:\n";
        reject(choice + "    match Choice.B:\n        case Choice.B:\n            assert(True)\n", "non-exhaustive");
        reject(choice + R"(    match Choice.B:
        case _:
            assert(True)
        case Choice.A(n):
            assert(False)
)", "unreachable match");
        reject(choice + R"(    match Choice.B:
        case Choice.B:
            assert(True)
        case Choice.B:
            assert(False)
)", "duplicate match");
        reject(choice + R"(    match Choice.B:
        case Choice.B:
            assert(True)
        case Choice.A():
            assert(False)
)", "binding count");
        reject(choice + R"(    match Choice.B:
        case Choice.B:
            assert(True)
        case Other.A(value):
            assert(False)
)", "pattern must name a variant");
        reject(choice + R"(    match Choice.A(1):
        case Choice.A(value):
            assert(value == 1)
        case _:
            assert(False)
    assert(value == 1)
)", "value");
        reject(choice + "    x: auto = Choice.A\n", "argument count");
        reject(choice + "    x: auto = Choice.A(True)\n", "expected i64");
        reject(choice + "    x: auto = Choice.Other\n", "unknown enum variant");
        reject("comptime x: auto = \"abc\".split(\"\")\n", "empty separator");
        reject("comptime x: auto = \"abc\".rsplit(\"a\", maxsplit=True)\n", "expected i64");
        reject("comptime x: auto = \"abc\".split(sep=\"a\", sep=\"b\")\n", "unknown or repeated");
        reject("comptime x: auto = \"abc\".splitlines(keepends=\"x\")\n", "expected bool");
        reject("comptime x: auto = \"\".join(\"abc\")\n", "Vec");
        reject("comptime x: auto = \"a,b\".split(\",\")[2]\n", "bounds");
        reject(R"(comptime:
    parts: auto = "a,b".split(",")
    view: auto = parts[:]
    parts.append("c")
    assert(len(view) == 2)
)", "after mutation");
        reject(R"(comptime:
    parts: auto = "a,b".split(",")
    for text in parts:
        parts.pop()
)", "iterated");
        reject(R"(comptime Parts: Vec[str] = "a,b".split(",")
def update() -> None:
    Parts.append("c")
)", "cannot modify");
        const std::string rows = R"(comptime:
    rows: auto = Vec[Vec[i32]]()
    rows.append(Vec[i32]())
    rows[0].append(1)
)";
        reject(rows + "    rows[0].append(False)\n", "expected i32");
        reject(rows + "    rows[-1][-2] = 5\n", "bounds");
        reject(rows + "    rows[0].pop()\n    rows[0].pop()\n", "empty Vec");
        reject(rows + "    view: auto = rows[0][:]\n    rows[0].append(3)\n    assert(view[0] == 1)\n", "after mutation");
        reject(rows + "    view: auto = rows[:]\n    rows[0][0] = 3\n    assert(view[0][0] == 1)\n", "after mutation");
        reject(rows + "    for item in rows:\n        rows[0].pop()\n", "iterated");
        reject(rows + "    for item in rows[0]:\n        rows.pop()\n", "iterated");
        reject(rows + "    alias: auto = rows\n    alias[0].append(3)\n", "read-only");
        reject(rows + "    rows[:][0].append(2)\n", "read-only");
        reject(rows + "    total: auto = sum(rows[0], rows[0].pop())\n", "mutates");
        reject("comptime invalid: auto = min(Vec[u8]())\n", "non-empty");
        reject(R"(def make() -> Vec[Vec[i32]]:
    result: auto = Vec[Vec[i32]]()
    result.append(Vec[i32]())
    return result
comptime Frozen: auto = make()
def bad() -> None:
    Frozen[0].append(1)
)", "cannot modify");
        (void)analyze_source(R"tp(from alloc import Box

def wrap[T](value: T) -> Box[T]:
    return Box[T](value)

def packet() -> Buffer:
    data: auto = Buffer(4)
    data.write(1, 255)
    data.write(2, 128)
    return data

comptime Seed: Buffer = packet()
comptime Cell: Box[i32] = wrap[i32](42)
comptime:
    b: auto = Seed
    assert(b.length() == 4 and len(b) == 4 and bool(b))
    assert(b.read(0) == 0 and b.read(1) == 255 and b.read(2) == 128)
    saved: auto = b
    b = Buffer(0)
    assert(not bool(b) and saved.read(1) == 255)
    rows: auto = Vec[Vec[Buffer]]()
    rows.append(Vec[Buffer]())
    rows[0].append(saved)
    rows[0][0].write(1, 11)
    assert(saved.read(1) == 255 and rows[0][0].read(1) == 11)
    taken: auto = rows[0].pop()
    taken.write(0, 99)
    assert(taken.read(0) == 99)
    boxes: auto = Vec[Box[i32]]()
    boxes.append(Cell)
    old: auto = boxes[0]
    *boxes[0] = *boxes[0] + 1
    assert(*old == 42 and *Cell == 42 and *boxes[0] == 43)
    array: auto = Box[Array[u8, 2]]([1, 4])
    *array = [42, 0]
    assert((*array)[0] == 42)
    page: auto = Buffer(4096)
    total: u32 = 0
    for i in range(page.length()):
        page.write(i, 1)
        total = total + page.read(i)
    assert(total == 4096)
)tp");
        reject("comptime invalid: auto = Vec[Vec[Slice[i32]]]()\n", "Vec");
        reject("comptime invalid: auto = \"\".join(Vec[i32]())\n", "Vec");
        const std::string sequence = R"(from alloc import Storage
@follows(Sized, Indexable[T], MutableIndexable[T], Iterable[T])
struct Rows[T]:
    cells: Storage[T]
    def get(self, n: i64) -> T:
        return self.cells[n]
    def set(self, n: i64, x: T) -> None:
        self.cells[n] = x
    def length(self) -> i64:
        return len(self.cells)
    def put(self, x: T) -> None:
        self.cells.initialize(x)
    def view(self) -> Slice[T]:
        return self.cells[:]
)";
        const auto block = sequence + R"(comptime:
    xs: auto = Rows(Storage[Vec[i32]](2))
    xs.put(Vec[i32]())
    xs[0].append(42)
)";
        reject(block + "    old: auto = xs[0][:]\n    xs[0].append(2)\n    assert(old[0] == 42)\n", "after mutation");
        reject(block + "    copy: auto = xs\n    copy[0].pop()\n", "read-only");
        reject(block + "    for row in xs:\n        xs.put(row)\n", "iterated");
        reject(block + "    xs.cells.reallocate(0)\n", "initialized length");
        reject(block + "    xs.cells.release()\n    xs.cells.take()\n", "empty Storage");
        reject(block + "    xs.put(Vec[i32]())\n    xs.put(Vec[i32]())\n", "uninitialized");
        reject(sequence + R"(comptime Items: auto = Rows(Storage[i32](1))
def change() -> None:
    Items.put(42)
)", "cannot modify");
        reject(sequence + R"(def fill(xs: Rows[i32]) -> None:
    xs.put(13)
comptime:
    xs: auto = Rows(Storage[i32](2))
    xs.put(42)
    view: auto = xs.view()
    fill(xs)
    assert(view[0] == 42)
)", "after mutation");
        reject(sequence + R"(def change() -> u32:
    xs: auto = Rows(Storage[Buffer](1))
    xs.put(Buffer(1))
    view: auto = xs.view()
    xs[0].write(0, 42)
    return view[0].read(0)
comptime Invalid: auto = change()
)", "after mutation");
        reject(R"(struct Plain:
    value: i64
    def length(self) -> i64:
        return self.value
comptime N: auto = len(Plain(3))
)", "@follows");
        reject("comptime a: auto = Buffer(-1)\n", "negative");
        reject("comptime a: auto = Buffer(1000001)\n", "limit");
        reject("comptime a: auto = Buffer(0).read(0)\n", "bounds");
        reject("comptime a: auto = Buffer(1).read(-1)\n", "bounds");
        reject("comptime:\n    a: auto = Buffer(1)\n    a.write(0, 256)\n", "255");
        reject("comptime A: auto = Buffer(1)\ndef f() -> None:\n    A.write(0, 42)\n", "cannot modify");
        reject("from alloc import Box\ncomptime B: auto = Box[u8](1)\ndef f() -> None:\n    *B = 2\n", "cannot modify");
        (void)taipan::analyze_source("from alloc import Box\ncomptime B: auto = Box[Buffer](Buffer(1))\n");
        reject("from alloc import Box\ncomptime:\n    a: auto = Box[i32](1)\n    b: auto = a\n    *b = 2\n", "read-only");
        reject(R"(comptime:
    data: auto = Vec[Buffer]()
    data.append(Buffer(1))
    view: auto = data[:]
    data[0].write(0, 5)
    assert(view[0].read(0) == 0)
)", "after mutation");
        reject(R"(def change(data: Buffer) -> None:
    data.write(0, 1)
comptime:
    change(Buffer(1))
)", "borrowed");
        reject("comptime a: auto = \"가\"[1]\n", "bounds");
        reject("comptime a: auto = \"🙂\"[::0]\n", "zero");
        reject(R"(struct Counter:
    n: i64
    def bump(self) -> None:
        self.n = self.n + 1
comptime counter: auto = Counter(0)
comptime:
    counter.bump()
)", "comptime");
        reject(R"(struct Cell:
    x: i64
    def put(self, n: i64) -> i64:
        self.x = n
        return n
comptime:
    cell: auto = Cell(1)
    cell.put(cell.put(2))
)", "overlapping receiver");
        reject(R"(struct Logger:
    def log(self) -> None:
        print(1)
comptime:
    logger: auto = Logger()
    logger.log()
)", "comptime");
        reject("comptime:\n    unsafe:\n        print(1)\n", "unsafe");
        reject("comptime:\n    for i in range(0, 2, 0):\n        assert(True)\n", "zero");
        reject("comptime:\n    while True:\n        continue\n", "limit");
        reject("def f() -> i64:\n    return f()\ncomptime a: auto = f()\n", "depth limit");
        reject("def bad() -> None:\n    print(1)\ncomptime:\n    bad()\n", "while evaluating bad");
        reject("@extern(\"C\")\ndef external() -> i32\ncomptime n: i32 = external()\n", "FFI");
        reject("def f(n: i64) -> None:\n    comptime x: auto = n + 1\n", "runtime-dependent");
        reject("def f(n: i64) -> None:\n    a: Array[i32, n] = []\n", "runtime-dependent");
        reject("def f() -> None:\n    comptime k: auto = 4\n    k = 3\n", "cannot shadow or reassign");
        reject("def f() -> None:\n    comptime n: u8 = 3\n    x: i32 = n\n", "expected i32");
        reject("def f() -> None:\n    comptime:\n        return\n", "control flow");
        reject(R"(from core.mem import size_of
proto Descriptor:
    def get(self) -> i32
struct Tag[T: Descriptor]:
    key: T
comptime size: auto = size_of[Tag[i32]]()
)", "required proto");
        std::cout << "comptime evaluation, limits, diagnostics and scope checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
