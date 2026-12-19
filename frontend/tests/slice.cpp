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
    throw std::runtime_error("invalid slice source accepted");
}
}
int main() {
    try {
        const auto result = analyze_source("def f(a: Array[i32, 3]) -> None:\n    view: auto = a[1:]\n    nested: auto = view[::-1]\n    print(nested[-1])\n    for item in nested:\n        print(item)\n");
        for (const auto& [id, info] : result.semantics.variables) {
            const auto* variable = std::get_if<AstVariableStmt>(&result.ast.stmt(id).kind);
            if (variable && result.semantics.types.name(info.type) != "Slice[i32]") throw std::runtime_error("slice type inference lost");
        }
        (void)analyze_source("def tail[T](s: Slice[T]) -> Slice[T]:\n    return s[1:]\ndef f(a: Array[i32, 2]) -> i32:\n    s: auto = tail(a[:])\n    return s[0]\n");
        reject("def f(s: Slice[i32]) -> None:\n    s[0] = 2\n", "read-only");
        reject("struct P:\n    x: i32\ndef f(s: Slice[P]) -> None:\n    s[0].x = 2\n", "read-only");
        reject("def f(a: Array[i32, 2]) -> None:\n    a[::0]\n", "step must not be zero");
        reject("def f(s: Slice[i32]) -> None:\n    s[::(1 - 1)]\n", "step must not be zero");
        reject("def f(s: Slice[i32]) -> None:\n    print(s[True])\n", "index requires an integer");
        reject("def f() -> None:\n    a: auto = [1, 2, 3]\n    s: auto = a[1:]\n    print(s[2])\n", "slice index out of bounds");
        reject("def f() -> None:\n    a: auto = [1, 2, 3]\n    s: auto = a[::-1][::2]\n    print(s[len(s)])\n", "slice index out of bounds");
        reject("def f(s: Slice[i32]) -> None:\n    s[0.5:]\n", "expected i64");
        (void)taipan::analyze_source("struct P:\n    view: Slice[i32]\n");
        reject("enum E:\n    View(value: Slice[i32])\n", "enum payload");
        reject("def f(s: Optional[Slice[i32]]) -> None:\n    return\n", "aggregate lifetime contracts");
        reject("def f(s: Array[Slice[i32], 2]) -> None:\n    return\n", "Array elements");
        reject("def f(s: Slice[i32]*) -> None:\n    return\n", "pointer target");
        reject("def f(s: Slice[i32]) -> None:\n    unsafe:\n        p: auto = &s\n", "Slice addresses");
        reject("@extern(\"C\")\ndef f(s: Slice[i32]) -> None\n", "external parameter");
        const std::string source = "def f(a:Array[i32,3])->None:\n  s:Slice[i32]=a[\n    1:\n  ]\n  print(s[-1])\n";
        const auto formatted = format_source(source);
        (void)analyze_source(formatted);
        if (formatted != format_source(formatted)) throw std::runtime_error("slice formatting unstable");
        if (!lint_source("def f(s: Slice[i32]) -> None:\n    for item in s:\n        print(item)\n").empty()) throw std::runtime_error("slice lint lost reads");
        std::cout << "slice inference, generic types, read-only access, restricted escape containers and formatting passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
