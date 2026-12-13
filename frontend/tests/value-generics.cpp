#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace taipan;
void reject(std::string_view source, std::string_view expected) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        if (std::string_view(error.what()).find(expected) != std::string_view::npos
            && error.span.start < error.span.end && error.span.end <= source.size()) return;
        throw std::runtime_error(std::string("unexpected diagnostic: ") + error.what());
    }
    throw std::runtime_error("invalid value argument accepted");
}
}

int main() {
    try {
        const auto program = analyze_source(R"(def twice(x: i64) -> i64:
    return x * 2

def count[T, comptime N: i64](xs: Array[T, N]) -> i64:
    return N

def test(xs: Array[i32, 4]) -> None:
    comptime n: auto = twice(2)
    print(count(xs))
    print(count[i32, n](xs))
    print(count[i32, 2 + 2](xs))
    print(count[i32, 4](xs))
)");
        unsigned count = 0;
        for (const auto& function : program.ast.functions()) {
            if (!function.name.starts_with("count[")) continue;
            if (function.name != "count[i32,4]" || function.parameters.size() != 1
                || function.parameters.front().type.array_length != 4)
                throw std::runtime_error("value parameter was not resolved in the concrete signature");
            ++count;
        }
        if (count != 1) throw std::runtime_error("equivalent value arguments did not reuse the same instance");

        (void)analyze_source(R"(struct Matrix[T, comptime R: i64, comptime C: i64]:
    rows: Array[Array[T, C], R]
    def cells(self) -> i64:
        return R * C

def cols[T, comptime R: i64, comptime C: i64](m: Matrix[T, R, C]) -> i64:
    return C

enum Batch[T, comptime N: i64]:
    Items(xs: Array[T, N])

comptime matrix: auto = Matrix[i32, 2, 2]([[1, 2], [3, 4]])
comptime:
    assert(matrix.cells() == 4 and cols(matrix) == 2)

def test(xs: Array[Array[i32, 2], 3]) -> None:
    m: auto = Matrix(xs)
    print(cols(m))
    print(m.cells())
    batch: Batch[i32, 2] = Batch.Items(xs[0])
)");

        (void)analyze_source(R"(proto Sized[comptime N: i64]:
    def row(self) -> Array[i32, N]

@follows(Sized[2])
struct Row:
    def row(self) -> Array[i32, 2]:
        return [1, 2]

def take[T: Sized[2]](x: T) -> Array[i32, 2]:
    return x.row()

comptime:
    assert(take(Row())[0] == 1)
    assert(take[Row](Row())[1] == 2)

def test() -> None:
    print(take(Row())[0])
)");

        (void)analyze_source(R"(def width[comptime N: i64](xs: Array[i32, N]) -> i64:
    return N

def paired[comptime N: i64](more: Array[i32, N + 1], xs: Array[i32, N]) -> i64:
    return N

def enabled[comptime Flag: bool]() -> bool:
    return Flag

def letter[comptime C: char]() -> char:
    return C

def test() -> None:
    print(width([]))
    print(paired([1, 2, 3], [1, 2]))
    print(enabled[True]())
    print(letter['가']())
)");

        // Each instantiation evaluates the same body with its own bindings.
        // The nested value argument references a function-local constant.
        const auto forwards = analyze_source(R"(def answer[comptime M: i64]() -> i64:
    return M

def forward[comptime N: i64]() -> i64:
    comptime incremented: auto = N + 1
    comptime:
        assert(incremented > N)
    return answer[incremented]()

def test() -> None:
    print(forward[1]())
    print(forward[2]())
)");
        unsigned answers = 0;
        for (const auto& function : forwards.ast.functions()) {
            if (function.name == "answer[2]") answers |= 1;
            if (function.name == "answer[3]") answers |= 2;
        }
        if (answers != 3) throw std::runtime_error("comptime locals leaked across specializations");

        (void)analyze_source(R"(def count[T, comptime N: i64](xs: Array[T, N]) -> i64:
    return N

def numbers() -> Array[i32, 3]:
    return [1, 2, 3]

def identity[T](x: T) -> T:
    return x

def test() -> None:
    comptime inferred: auto = count(numbers())
    comptime explicit: i64 = count[i32, 3]([1, 2, 3])
    comptime literal: auto = count([1, 2, 3])
    comptime typed: u8 = identity(42)
    comptime:
        assert(inferred == 3 and inferred == explicit and explicit == literal)
        assert(typed == 42)
        assert(identity(2) + 1 == 3)
        assert(identity(2.5) == 2.5)
        assert(identity[str]("가") == "가")
)");
        (void)analyze_source(R"(struct Pair[T]:
    a: T
    b: T
    def make(a: T, b: T) -> Self:
        return Pair[T](a, b)
    def first(self) -> T:
        return self.a
    def swap(self) -> None:
        tmp: T = self.a
        self.a = self.b
        self.b = tmp

def extract[T](p: Pair[T]) -> T:
    return p.first()

comptime:
    pair: auto = Pair[str].make("one", "two")
    saved: auto = pair
    pair.swap()
    assert(extract(pair) == "two" and saved.first() == "one")
    assert(Pair[f32].make(0.25, 0.5).first() == 0.25)
)");
        reject(R"(proto HasValue:
    def value(self) -> i64
struct Implicit:
    def value(self) -> i64:
        return 1
def only[T: HasValue](x: T) -> i64:
    return x.value()
def test() -> None:
    comptime x: auto = only(Implicit())
)", "required proto");
        reject(R"(proto Tagged[comptime N: i64]:
    def tag(self) -> i64
@follows(Tagged[1])
struct First:
    def tag(self) -> i64:
        return 1
def second[T: Tagged[2]](x: T) -> i64:
    return x.tag()
comptime x: auto = second[First](First())
)", "required proto");
        reject(R"(def same[comptime N: i64](a: Array[i32, N], b: Array[i32, N]) -> None:
    return
def test() -> None:
    same([1], [1, 2])
)", "conflicting inference for comptime parameter N");
        reject(R"(def f[comptime N: i64](xs: Array[i32, N + 1]) -> i64:
    return N
def test() -> None:
    print(f([1, 2]))
)", "cannot infer comptime parameter");
        reject(R"(def f[comptime N: i64](xs: Array[i32, N + 1]) -> i64:
    return N
def test() -> None:
    print(f[3]([1, 2]))
)", "length mismatch");
        reject(R"(def f[comptime N: i8](xs: Array[i32, N]) -> i8:
    return N
def test(xs: Array[i32, 128]) -> None:
    print(f(xs))
)", "parameter range");
        reject(R"(def f[comptime N: i64]() -> i64:
    N = 1
    return N
)", "cannot reassign a comptime parameter");
        reject(R"(def f[comptime N: str]() -> None:
    return
)", "comptime parameter");
        reject(R"(def f[comptime N: f32]() -> None:
    return
)", "comptime parameter");
        std::cout << "value generic inference, normalization, constraints and diagnostics passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
