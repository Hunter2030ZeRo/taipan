#include "driver/driver.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
void reject(const std::string& source, std::string_view message) {
    try { (void)compile(source, OutputKind::Check); }
    catch (const DiagnosticError& error) {
        if (error.kind == DiagnosticKind::Semantic && std::string_view(error.what()).find(message) != std::string_view::npos
            && error.span.start < error.span.end && error.span.end <= source.size()) return;
        throw std::runtime_error(std::string("unexpected diagnostic: ") + error.what());
    }
    throw std::runtime_error("escaping slice accepted");
}
}
int main() {
    try {
        const std::string identity = "def identity[T](value: T) -> T:\n    return value\n";
        const std::string tail = "def tail(s: Slice[i32]) -> Slice[i32]:\n    return s[1:]\n";
        reject("def f() -> Slice[i32]:\n    a: Array[i32, 2] = [1, 2]\n    return a[:]\n", "function-local array");
        reject("def f(a: Array[i32, 2]) -> Slice[i32]:\n    return a[:]\n", "function-local array");
        reject(identity + "def f() -> Slice[i32]:\n    a: Array[i32, 2] = [1, 2]\n    return identity(a[:])\n", "function-local array");
        reject(tail + "def f() -> Slice[i32]:\n    return tail([i32(1), i32(2)][:])\n", "function-local array");
        reject(tail + "def f(s: Slice[i32], flag: bool) -> Slice[i32]:\n    a: Array[i32, 2] = [1, 2]\n    result: auto = s\n    if flag:\n        result = tail(a[:])\n    return result\n", "function-local array");
        const auto report = compile(tail + "def forward(s: Slice[i32]) -> Slice[i32]:\n    return tail(s)\n", OutputKind::Memory);
        if (report.find("Slice return borrows parameter(s): 0") == std::string::npos) throw std::runtime_error("return dependency not reported");
        (void)compile(identity + tail + "@no_alloc\ndef f(s: Slice[i32], flag: bool) -> Slice[i32]:\n    a: Array[i32, 2] = [1, 2]\n    result: auto = a[:]\n    result = identity(s)\n    if flag:\n        result = tail(result)\n    return result\n", OutputKind::Check);
        const std::string prefix = "def f(x: i32) -> None:\n    a: Array[i32, 1] = [x]\n    keep: auto = a[:]\n    for i in range(3):\n        a[0] = i32(i)\n";
        reject(prefix + "        current: auto = a[:]\n        print(keep[0])\n        keep = current\n    print(keep[0])\n", "earlier view is still live");
        (void)compile(prefix + "        print(keep[0])\n        current: auto = a[:]\n        keep = current\n    print(keep[0])\n", OutputKind::Check);
        (void)compile("@no_alloc\ndef f(s: Slice[i32], n: i64) -> Slice[i32]:\n    for i in range(n):\n        s = s[1:]\n    return s\n", OutputKind::Check);
        std::cout << "slice return dependencies, rebinding, branch joins, loop backing lifetimes and no_alloc passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
