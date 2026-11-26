#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void reject(const std::string& source, const char* expected) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(expected) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid integer operation accepted");
}
}

int main() {
    try {
        using namespace taipan;
        for (const auto* type : {"i32", "i64", "u32"}) {
            for (const auto* op : {"/", "//", "%", "&", "|", "^", "<<", ">>"}) {
                const auto result = analyze_source(std::string("def f(a: ") + type + ", b: " + type
                    + ") -> None:\n    x: auto = a " + op + " b\n    print(x)\n");
                const auto expected = std::string(op) == "/" ? result.semantics.types.f64()
                    : std::string(type) == "i32" ? result.semantics.types.i32()
                    : std::string(type) == "u32" ? result.semantics.types.u32() : result.semantics.types.i64();
                require(result.semantics.variables.begin()->second.type == expected, "wrong operator result type");
            }
        }
        (void)analyze_source("def f(a: u32, n: i64) -> u32:\n    return ~a << n\n");
        (void)analyze_source("def f() -> f64:\n    return 7 / 2\n");
        (void)analyze_source("def f() -> f32:\n    return 7.0 / 2.0\n");
        (void)analyze_source("def f() -> i64:\n    return -~(-3) | 2 ^ 1 & 7 << 1 + 2\n");
        const auto formatted = format_source("def f(a:i64,n:i64)->i64:\n  return ~(a//2)%3&a|a^a<<n>>1\n");
        require(formatted.find("~(a // 2) % 3 & a | a ^ a << n >> 1") != std::string::npos, "bad bitwise formatting");
        require(format_source(formatted) == formatted, "integer formatting not idempotent");
        for (const auto* op : {"/", "//", "%"})
            reject(std::string("def f() -> None:\n    z: auto = 2 - 2\n    print(7 ") + op + " z)\n", "division or modulo by zero");
        reject("def f() -> i32:\n    return -2147483648 // -1\n", "out of range");
        reject("def f() -> i64:\n    return -9223372036854775808 // -1\n", "out of range");
        (void)analyze_source("def f() -> i64:\n    return -9223372036854775808 % -1\n");
        for (const auto* count : {"-1", "32", "16 + 16", "~0"})
            reject(std::string("def f(a: i32) -> i32:\n    return a << (") + count + ")\n", "shift count");
        reject("def f(a: i64) -> i64:\n    n: auto = 1 << 6\n    return a >> n\n", "shift count");
        reject("def f(a: f64) -> f64:\n    return a & a\n", "integer operands");
        reject("def f() -> f64:\n    return 1.0 // 2.0\n", "integer operands");
        reject("def f() -> f64:\n    return 1.0 % 2.0\n", "integer operands");
        reject("def f() -> bool:\n    return ~True\n", "integer");
        reject("def f() -> i32:\n    return 7 / 2\n", "expected i32, got f64");
        reject("def f() -> f32:\n    return 7 / 2\n", "expected f32, got f64");
        reject("def f(a: i32, b: i64) -> i32:\n    return a & b\n", "expected i32");
        reject("def f(a: i64, b: f64) -> i64:\n    return a >> b\n", "integer operands");
        reject("def __taipan_int_floor() -> None:\n    return\ndef f(a: i64) -> i64:\n    return a // 2\n", "runtime symbol conflicts");
        require(lint_source("def f(a: i64) -> i64:\n    return ~a\n").empty(), "inversion lost lint reads");
        std::cout << "integer frontend checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
