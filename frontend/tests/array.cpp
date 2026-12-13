#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
void reject(const std::string& source, std::string_view message) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        if (std::string_view(error.what()).find(message) != std::string_view::npos
            && error.span.start < error.span.end && error.span.end <= source.size()) return;
        throw std::runtime_error(std::string("unexpected diagnostic: ") + error.what());
    }
    throw std::runtime_error("invalid array source accepted: " + source);
}
}
int main() {
    try {
        for (const auto* source : {
            "def f() -> Array[i32, 0]:\n    return []\n",
            "def f() -> Array[i32, 1+1]:\n    return [1, 2]\n",
            "struct Point:\n    x: i32\ndef f(points: Array[Point, 1]) -> i32:\n    return points[0].x\n",
            "def f() -> i64:\n    values: auto = [1, 2]\n    return values[-2]\n",
            "def f[T](a: Array[T, 2]) -> T:\n    return a[0]\ndef g() -> bool:\n    return f([True, False])\n",
            "def f() -> Array[Array[i32, 1], 2]:\n    return [[1], [2]]\n",
            "def f(a: Array[i32, 2], i: u64) -> i32:\n    a[i] = 3\n    return a[i]\n"}) (void)analyze_source(source);
        for (const auto* expression : {"[1, 2][2]", "[1, 2][-3]", "[1][u64(18446744073709551615)]", "[1][True]", "[1][0.5]"})
            reject(std::string("def f() -> i64:\n    return ") + expression + "\n", "index");
        reject("def f() -> None:\n    a: auto = []\n", "empty array");
        reject("def f() -> Array[i32, 2]:\n    return [1]\n", "length");
        reject("def f() -> Array[i32, 1]:\n    return [True]\n", "expected i32");
        reject("def f() -> Array[str, 1]:\n    return [\"x\"]\n", "Array elements");
        reject("def f() -> Array[Buffer, 1]:\n    return [Buffer(1)]\n", "Array elements");
        reject("def f() -> Slice[Buffer]:\n    return [Buffer(1)]\n", "Array elements");
        (void)analyze_source("def f() -> None:\n    a: auto = [1, 2]\n    a[0:1]\n");
        reject("def f() -> Array[i32, -1]:\n    return []\n", "length");
        reject("def f() -> Array[i32, 1+1]:\n    return [1]\n", "length");
        reject("struct Recursive:\n    values: Array[Recursive, 1]\n", "recursive");
        reject("struct Holder:\n    values: Array[i32, 1]\n    def change(self) -> i64:\n        self.values[0] = 2\n        return 0\ndef f(h: Holder) -> None:\n    h.values[h.change()] = 3\n", "overlapping receiver mutation");
        reject("def first[T](a: Array[T, 2]) -> T:\n    return a[0]\ndef f() -> i64:\n    return first([1, 2, 3])\n", "length");
        const std::string multiline = "def f(\n x:Array[i32,2],\n)->Array[i32,2]:\n  a:Array[i32,2]=[\n    1, # first\n    2,\n  ]\n  return a\n";
        (void)analyze_source(multiline);
        const auto formatted = format_source(multiline);
        (void)analyze_source(formatted);
        if (format_source(formatted) != formatted || formatted.find("= [") == std::string::npos)
            throw std::runtime_error("multiline array formatting is not stable");
        const auto generic = format_source(
            "def pair[T,comptime N:i64](a:Array[T,N*2])->T:\n  comptime:\n    assert(N>0)\n  return a[0]\n"
            "def f()->i32:\n  comptime n:auto=1\n  return pair[i32,n*1]([1,2])\n");
        if (generic.find("pair[T, comptime N: i64](a: Array[T, N * 2])") == std::string::npos ||
            generic.find("pair[i32, n * 1]") == std::string::npos || format_source(generic) != generic)
            throw std::runtime_error("comptime multiplication formatted as a pointer");
        std::cout << "array types, literals, generic shape, bounds, rejected resources and multiline formatting passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
