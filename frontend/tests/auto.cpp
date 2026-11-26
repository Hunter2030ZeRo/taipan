#include <iostream>
#include <stdexcept>
#include <string>

#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/tools.hpp"

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void reject(const std::string& source, taipan::DiagnosticKind kind, const char* message) {
    try {
        (void)taipan::analyze_source(source);
    } catch (const taipan::DiagnosticError& error) {
        require(error.kind == kind, "wrong auto diagnostic phase");
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid auto diagnostic span");
        return;
    }
    throw std::runtime_error("invalid auto declaration accepted");
}
}

int main() {
    try {
        using namespace taipan;
        const std::string source =
            "struct Point:\n    x: i32\n    def value(self) -> i32:\n        return self.x\n"
            "def main() -> None:\n"
            "    number: auto = 1 + 2 * 3\n"
            "    negative: auto = -9223372036854775808\n"
            "    flag: auto = number > 0 and not False\n"
            "    narrow: i32 = 4\n"
            "    alias: auto = narrow\n"
            "    arithmetic: auto = 2 + alias * 3\n"
            "    call: auto = make()\n"
            "    point: auto = Point(2)\n"
            "    method: auto = point.value()\n"
            "    field: auto = Point(3).x\n"
            "    data: auto = Buffer(2)\n"
            "    byte: auto = data.read(0)\n"
            "    size: auto = data.length()\n"
            "    number = 8\n"
            "    assert(flag)\n"
            "def make() -> u32:\n    return 4294967295\n";
        const auto frontend = analyze_source(source);
        const auto& model = frontend.semantics;
        unsigned checked = 0;
        for (const auto& [id, info] : model.variables) {
            const auto& variable = std::get<AstVariableStmt>(frontend.ast.stmt(id).kind);
            TypeId expected;
            if (variable.name == "number" || variable.name == "negative" || variable.name == "size") expected = model.types.i64();
            else if (variable.name == "flag") expected = model.types.boolean();
            else if (variable.name == "call" || variable.name == "byte") expected = model.types.u32();
            else if (variable.name == "point") expected = model.structures.front().type;
            else if (variable.name == "data") expected = model.types.buffer();
            else expected = model.types.i32();
            require(info.type == expected, "wrong inferred initializer type");
            require(model.expressions.at(variable.initializer).type == info.type, "initializer type differs from inferred local");
            ++checked;
        }
        require(checked == 13, "missing auto annotations");
        require(model.assignments.size() == 1 && model.assignments.begin()->second.type == model.types.i64(),
                "reassignment lost inferred type");
        const auto tokens = Lexer("auto auto_name\n").lex();
        require(tokens[0].kind == TokenKind::Auto && tokens[1].kind == TokenKind::Identifier,
                "auto keyword or identifier boundary lost");
        const std::string dirty = "def f()->None:\n  x:auto=1+2 # saved\n  print(x)\n";
        const auto formatted = format_source(dirty);
        require(formatted == "def f() -> None:\n    x: auto = 1 + 2  # saved\n    print(x)\n", "formatter changed auto declaration");
        require(format_source(formatted) == formatted, "auto format is not idempotent");
        require(lint_source("def f() -> None:\n    unused: auto = 1\n").size() == 1, "auto local lost lint symbol");
        (void)analyze_source("def f() -> None:\n    for i in range(2):\n        x: auto = i\n        print(x)\n");
        (void)analyze_source("def f() -> None:\n    x: auto = (1 + 2) * (3 + 4)\n    flag: auto = 1 < 2\n");
        reject("def f() -> None:\n    x: auto = 1\n    x = True\n", DiagnosticKind::Semantic, "expected i64");
        reject("def f() -> i32:\n    x: auto = 1\n    return x\n", DiagnosticKind::Semantic, "expected i32");
        reject("def f(x: i32, y: i64) -> None:\n    z: auto = x + y\n", DiagnosticKind::Semantic, "expected i32");
        reject("def f() -> None:\n    x: auto = x\n", DiagnosticKind::Semantic, "unknown local");
        reject("def f() -> None:\n    x: auto = 1\n    x: auto = 2\n", DiagnosticKind::Semantic, "duplicate local");
        reject("def f() -> None:\n    x: auto = print(1)\n", DiagnosticKind::Semantic, "must produce a value");
        reject("def f() -> None:\n    x: auto = g()\ndef g() -> None:\n    return\n", DiagnosticKind::Semantic, "must produce a value");
        const auto text = analyze_source("def f() -> None:\n    x: auto = \"text\"\n");
        require(text.semantics.variables.begin()->second.type == text.semantics.types.string(), "auto string was not inferred");
        reject("def f() -> None:\n    x: auto = range(2)\n", DiagnosticKind::Semantic, "only as a for iterable");
        reject("def f() -> None:\n    x: auto = 9223372036854775808\n", DiagnosticKind::Semantic, "64-bit range");
        reject("def f(x: auto) -> None:\n    return\n", DiagnosticKind::Semantic, "initialized local variables");
        reject("def f() -> auto:\n    return 1\n", DiagnosticKind::Semantic, "initialized local variables");
        reject("struct S:\n    x: auto\n", DiagnosticKind::Semantic, "initialized local variables");
        reject("proto P:\n    def f(self) -> auto\n", DiagnosticKind::Semantic, "initialized local variables");
        reject("def f() -> None:\n    x: auto\n", DiagnosticKind::Parse, "expected `=`");
        reject("def f() -> None:\n    x: auto =\n", DiagnosticKind::Parse, "expected expression");
        reject("def auto() -> None:\n    return\n", DiagnosticKind::Parse, "function name");
        reject("def f() -> None:\n    auto: i64 = 1\n", DiagnosticKind::Parse, "expected statement");
        reject("struct auto:\n    x: i32\n", DiagnosticKind::Parse, "struct name");
        std::cout << "auto frontend inference and diagnostics passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
