#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid enum/Optional program accepted");
}
const std::string declaration = "enum E:\n    A(value: i64)\n    B\n";
}
int main() {
    try {
        using namespace taipan;
        const auto source = declaration +
            "def pick(x: Optional[i64]) -> i64:\n"
            "    if x is None:\n        return 0\n    return x + 1\n"
            "def inspect(x: E) -> i64:\n"
            "    match x:\n        case E.A(n):\n            return n\n        case E.B:\n            return 0\n"
            "def f() -> None:\n    x: auto = E.A(1)\n    y: Optional[E] = x\n"
            "    if y is not None:\n        print(inspect(y))\n"
            "    z: Optional[Optional[str]] = \"a\"\n"
            "    if z is not None and len(z) > 0:\n        print(z)\n"
            "    if z is None or len(z) > 0:\n        print(True)\n"
            "    match z:\n        case None:\n            print(z)\n        case value:\n            print(value)\n"
            "    n: auto = None\n    print(n)\n";
        const auto result = [&] {
            try { return analyze_source(source); }
            catch (const DiagnosticError& error) {
                std::cerr << "at: " << source.substr(error.span.start, error.span.end - error.span.start) << '\n';
                throw;
            }
        }();
        require(result.semantics.enums.size() == 1 && !result.semantics.narrowed_reads.empty(), "missing enum or narrowing metadata");
        require(result.semantics.matches.size() == 2 && !result.semantics.optional_promotions.empty(), "missing match or promotion metadata");
        const auto formatted = format_source(source);
        require(format_source(formatted) == formatted, "enum formatter is not idempotent");
        (void)analyze_source(formatted);
        require(lint_source("def f(x: bool) -> None:\n    match x:\n        case True:\n            print(1)\n        case False:\n            print(0)\n").empty(), "match subject lost lint reads");
        const auto unused = lint_source(declaration + "def f(x: E) -> None:\n    match x:\n        case E.A(n):\n            return\n        case _:\n            return\n");
        require(unused.size() == 1 && unused[0].code == "TP1001", "pattern binding missing unused warning");
        reject(declaration + "def f(x: E) -> None:\n    match x:\n        case E.B:\n            return\n", "non-exhaustive");
        reject(declaration + "def f(x: E) -> None:\n    match x:\n        case E.A(a):\n            return\n        case E.A(b):\n            return\n", "duplicate match");
        reject(declaration + "def f(x: E) -> None:\n    match x:\n        case _:\n            return\n        case E.B:\n            return\n", "unreachable match");
        reject(declaration + "def f() -> None:\n    x: auto = E.A\n", "argument count");
        reject(declaration + "def f() -> None:\n    x: auto = E.A(True)\n", "expected i64");
        reject(declaration + "def f() -> None:\n    x: auto = E.Unknown\n", "unknown enum variant");
        reject(declaration + "def f(x: E) -> None:\n    match x:\n        case E.A():\n            return\n        case E.B:\n            return\n", "binding count");
        reject("enum E:\n    A\n    A\n", "duplicate enum variant");
        reject("enum E:\n    A(x: E)\n", "recursive value enum");
        reject("enum E:\n    A(x: Optional[E])\n", "recursive value enum");
        reject("struct S:\n    x: E\nenum E:\n    A(x: S)\n", "recursive value struct");
        (void)taipan::analyze_source("enum E:\n    A(x: Buffer)\n");
        reject("struct S:\n    x: E\nenum E:\n    A(x: Self)\n", "unknown type: Self");
        (void)taipan::analyze_source("def f(x: Optional[Buffer]) -> None:\n    return\n");
        reject("def f(x: Optional[i64, str]) -> None:\n    return\n", "exactly one type");
        reject("def f(x: Optional[i64]) -> i64:\n    return x\n", "expected i64");
        reject("def f(x: Optional[i64]) -> None:\n    if x is not None:\n        x = None\n        print(x + 1)\n", "print requires");
        reject("def f(x: Optional[i64]) -> None:\n    if x is not None:\n        print(x)\n    print(x + 1)\n", "print requires");
        reject("def f(x: Optional[i64]) -> None:\n    if x is not None:\n        while True:\n            print(x + 1)\n            x = None\n", "print requires");
        reject("def f(x: Optional[i64]) -> None:\n    if x is None and x > 0:\n        return\n", "invalid binary operand");
        reject("def f() -> None:\n    print(None == None)\n", "invalid binary operand");
        const std::string propagation =
            "def flag(value: Result[i64, str]) -> Result[bool, str]:\n"
            "    return Result.Ok(try value > 0)\n";
        (void)analyze_source(propagation);
        (void)analyze_source("def f(x: Result[None, str]) -> Result[None, str]:\n"
                             "    try x\n    return Result.Ok(None)\n");
        require(format_source(propagation) == propagation, "try must be separated from its operand");
        reject("def f(x: i64) -> Result[i64, str]:\n    return Result.Ok(try x)\n", "Result[T, E] operand");
        reject("def f(x: Result[i64, str]) -> i64:\n    return try x\n", "function returning Result");
        reject("def f(x: Result[i64, i32]) -> Result[i64, str]:\n    return Result.Ok(try x)\n", "propagated error type");
        reject("def f(x: Result[i64, str]) -> None:\n    match x:\n        case Result.Ok(v):\n            print(v)\n", "non-exhaustive");
        reject("enum Result[T, E]:\n    Ok(x: T)\n    Err(e: E)\n"
               "def f(x: Result[i64, str]) -> Result[i64, str]:\n    return Result.Ok(try x)\n", "Result[T, E] operand");
        std::cout << "enum, exhaustive match, Result and Optional frontend checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
