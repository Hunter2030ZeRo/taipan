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
)tp");
#else
        reject("comptime x: str = \"가\".upper()\n", "ICU");
#endif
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
        reject("comptime a: auto = \"a\".split()\n", "runtime collection");
        reject("comptime a: auto = Buffer(2)\n", "Buffer");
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
