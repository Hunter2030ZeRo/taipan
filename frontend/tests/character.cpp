#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/utf8.h"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid char diagnostic span");
        return;
    }
    throw std::runtime_error("invalid char program accepted");
}
}
int main() {
    try {
        using namespace taipan;
        const auto model = analyze_source(
            "struct Box[T]:\n    value: T\n"
            "def identity[T](x: T) -> T:\n    return x\n"
            "def value() -> char:\n    return '가'\n"
            "def main() -> None:\n"
            "    c: auto = identity('가')\n"
            "    box: Box[char] = Box[char](c)\n"
            "    letters: Array[char, 2] = ['A', '가']\n"
            "    view: Slice[char] = letters[:]\n"
            "    maybe: Optional[char] = c\n"
            "    print(char(65))\n    print(str(box.value))\n    print(u32(c))\n");
        const auto& types = model.semantics.types;
        require(types.is_copy_value(types.character()) && !types.is_numeric(types.character()) && !types.is_resource(types.character()), "char scalar traits incorrect");
        unsigned literal_count = 0;
        for (const auto& [id, info] : model.semantics.expressions)
            if (const auto* character = std::get_if<AstCharExpr>(&model.ast.expr(id).kind)) {
                require(info.type == types.character(), "char literal typed incorrectly");
                require(taipan_unicode_scalar_valid(character->value), "invalid char in AST");
                ++literal_count;
            }
        require(literal_count >= 3, "char literals lost during generic specialization");
        for (const auto literal : {"'\\0'", "'\\n'", "'\\r'", "'\\t'", "'\\\\'", "'\\\''", "'\\\"'", "'#'", "'😀'"})
            (void)analyze_source(std::string("def f() -> char:\n    return ") + literal + "\n");
        for (const auto literal : {"''", "'AB'", "'é'"})
            reject(std::string("def f() -> char:\n    return ") + literal + "\n", "exactly one Unicode scalar");
        reject("def f() -> char:\n    return 'A\n", "unterminated char");
        reject("def f() -> char:\n    return '\\q'\n", "unsupported char escape");
        for (const auto bytes : {std::string("\xc0\xaf"), std::string("\xed\xa0\x80"), std::string("\xf4\x90\x80\x80")})
            reject("def f() -> char:\n    return '" + bytes + "'\n", "Unicode scalar");
        for (const auto expression : {"char(-1)", "char(55296)", "char(57343)", "char(1114112)", "char(u64(18446744073709551615))", "char(\"\")", "char(\"ab\")"})
            reject(std::string("def f() -> char:\n    return ") + expression + "\n", "Unicode scalar");
        for (const auto expression : {"'a' + 'b'", "'a' * 'b'", "~'a'", "-'a'", "char(True)", "char(1.0)", "str(1)", "f32('a')"})
            reject(std::string("def f() -> None:\n    x: auto = ") + expression + "\n", expression[0] == '\'' ? "invalid binary" : "requires");
        reject("def f() -> char:\n    return 65\n", "integer literal requires");
        reject("def f() -> char:\n    return \"A\"\n", "expected char");
        reject("def f() -> str:\n    return 'A'\n", "expected str");
        reject("def f() -> u8:\n    return u8('가')\n", "overflow");
        reject("struct char:\n    x: i32\n", "reserved type name");
        reject("def f[char](x: char) -> char:\n    return x\n", "reserved type parameter");
        reject("def bad[T]() -> T:\n    return 'A'\n", "type parameter");
        reject("@extern(\"C\")\ndef f(x: char) -> None\n", "external parameter");
        reject("@extern(\"C\")\ndef f() -> char\n", "external result");
        const auto string_index = analyze_source("def f() -> str:\n    return \"가\"[0]\n");
        require(string_index.semantics.functions[0].return_type == string_index.semantics.types.string(), "str indexing changed");
        const std::string dirty = "def f()->char:\n  c:auto='#' # comment\n  return c\n";
        const auto formatted = format_source(dirty);
        require(formatted == "def f() -> char:\n    c: auto = '#'  # comment\n    return c\n", "char formatting incorrect");
        require(format_source(formatted) == formatted, "char formatting not idempotent");
        std::cout << "char frontend, Unicode, conversions and diagnostics passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
