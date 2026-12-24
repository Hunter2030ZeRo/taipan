#include "taipan/tools.hpp"
#include "taipan/frontend.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/support/diagnostic.hpp"
#include "format_cases.hpp"
#include "lint_cases.hpp"
#include "diagnostic_cases.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject(const std::string& source, const std::string& message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("invalid test/assert accepted");
}
}

int main() {
    try {
        test_format_cases();
        test_lint_cases();
        test_diagnostic_cases();
        const std::string source = "# heading\r\ndef f( a:i32,_b:i64 )->i32:\r\n"
            "\t# body comment\r\n\tvalue:i32=a+-2   # keep # text\r\n\treturn value   \r\n";
        const auto formatted = taipan::format_source(source);
        require(formatted == "# heading\ndef f(a: i32, _b: i64) -> i32:\n"
            "    # body comment\n    value: i32 = a + -2  # keep # text\n    return value\n", "incorrect formatting");
        require(taipan::format_source(formatted) == formatted, "formatter not idempotent");
        require(taipan::format_source("def f(a:i32)->i32:\n  x:i32=(a+1)*(-2)\n  return x\n")
            .find("x: i32 = (a + 1) * (-2)") != std::string::npos, "grouped operand spacing");
        const auto strings = taipan::format_source("def f()->None:\n  print(\"# \\\" text  \\n\") # tail\n");
        require(strings.find("\"# \\\" text  \\n\"") != std::string::npos, "string content changed");
        require(taipan::format_source("struct P:\n  x:i32\ndef f()->None:\n  p:P=P(x = 1)\n")
            .find("P(x=1)") != std::string::npos, "keyword argument spacing");
        const auto trivia = taipan::Lexer("def f()->None:\n    print(\"# string\") # comment\n").lex_with_trivia();
        unsigned comments = 0;
        for (const auto& item : trivia.trivia) if (item.kind == taipan::TriviaKind::Comment) ++comments;
        require(comments == 1, "lexer confused strings and comment trivia");
        require(taipan::format_source("").empty(), "empty source changed");
        const auto lint = taipan::lint_source("def f(a: i32, _b: i32) -> None:\n"
            "    unused: i32 = 1\n    _intentional: i32 = 2\n    unused = 3\n");
        require(lint.size() == 2 && lint[0].code == "TP1002" && lint[1].code == "TP1001",
                "unused diagnostics or underscore exemption wrong");
        require(taipan::lint_source("def f(a: i32) -> i32:\n    x: i32 = a\n    return x\n").empty(), "read values marked unused");
        require(taipan::lint_source("def f(self: i32) -> None:\n    return\n").size() == 1,
                "ordinary parameter named self incorrectly exempted");
        require(taipan::lint_source("struct A:\n    def f(self) -> None:\n        return\n").empty(),
                "receiver incorrectly warned as unused");
        const auto tests = taipan::discover_tests("@test\n@no_alloc\ndef works() -> None:\n    assert(True)\n"
            "def helper() -> None:\n    return\n");
        require(tests.size() == 1 && tests[0].name == "works", "test discovery wrong");
        const auto properties = taipan::discover_tests(
            "@property\ndef keeps(xs: Vec[i16], n: u64, b: bool) -> None:\n    assert(True)\n");
        require(properties.size() == 1 && properties[0].parameters.size() == 3 &&
                properties[0].parameters[0].name == "xs" && properties[0].parameters[0].type == "Vec[i16]" &&
                properties[0].parameters[1].type == "u64" && properties[0].parameters[2].type == "bool",
                "property discovery lost parameter order or types");
        reject("@property\ndef f() -> None:\n    return\n", "with parameters");
        reject("@property\ndef f(x: i8) -> bool:\n    return True\n", "returning None");
        reject("@property\ndef f(x: str) -> None:\n    return\n", "inputs");
        reject("@property\ndef f(x: Vec[Vec[u8]]) -> None:\n    return\n", "inputs");
        reject("@property\ndef f[T](x: T) -> None:\n    return\n", "concrete");
        reject("@property\n@test\ndef f(x: i8) -> None:\n    return\n", "conflicting");
        reject("@requires(x)\ndef f(x: i32) -> i32:\n    return x\n", "expected bool");
        reject("@requires\ndef f(x: i32) -> None:\n    return\n", "one boolean expression");
        reject("@ensures(True, False)\ndef f(x: i32) -> None:\n    return\n", "one boolean expression");
        reject("@requires(result > 0)\ndef f(x: i32) -> i32:\n    return x\n", "pure expression");
        reject("@ensures(result)\ndef f(x: bool) -> None:\n    return\n", "pure expression");
        reject("@requires(True)\ndef f(result: bool) -> bool:\n    return result\n", "reserved");
        reject("@ensures(print(x))\ndef f(x: i32) -> None:\n    return\n", "pure expression");
        reject("@property(5)\ndef f(x: i8) -> None:\n    return\n", "does not accept");
        reject("struct A:\n    @property\n    def f(self, x: i32) -> None:\n        return\n", "top-level");
        reject("@test\ndef f(a: i32) -> None:\n    return\n", "no parameters");
        reject("@test\ndef f() -> bool:\n    return True\n", "returning None");
        reject("struct A:\n    @test\n    def f(self) -> None:\n        return\n", "top-level");
        reject("@test\n@test\ndef f() -> None:\n    return\n", "duplicate test");
        reject("@test(1)\ndef f() -> None:\n    return\n", "does not accept arguments");
        reject("def f() -> None:\n    assert(1)\n", "expected bool");
        reject("def f() -> None:\n    assert()\n", "one bool argument");
        reject("def f() -> None:\n    assert(True, False)\n", "one bool argument");
        reject("def __taipan_assert() -> None:\n    return\ndef f() -> None:\n    assert(True)\n", "runtime symbol conflicts");
        std::cout << "formatting, trivia, lint, tests and assert signatures passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
