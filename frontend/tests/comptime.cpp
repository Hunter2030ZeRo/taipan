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
        reject("def f() -> None:\n    comptime a: auto = [1, 2]\n    a[0] = 3\n", "cannot modify a comptime");
        reject("comptime:\n    assert(False)\n", "assertion failed");
        reject("comptime a: u8 = 255 + 1\n", "overflow");
        reject("comptime a: auto = 3 // 0\n", "zero");
        reject("comptime a: auto = 1 << 64\n", "shift");
        reject("comptime a: auto = [1, 2][2]\n", "bounds");
        reject("comptime a: bool = 1\n", "expected bool");
        reject("comptime a: auto = Buffer(2)\n", "Buffer");
        reject("comptime a: auto = 1.0\n", "unsupported");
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
