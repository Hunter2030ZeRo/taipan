#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
ForeignModule module(const AstImport& source) {
    ForeignModule result;
    result.types = {{"Handle", "", "c:@S@Handle"}, {"Value", "i32"}};
    result.functions = {{"add", source.alias + "_add", "i32", {{"i32", false}, {"i32", false}}},
                        {"handle", source.alias + "_handle", "Handle*", {}},
                        {"read", source.alias + "_read", "i32", {{"Handle*", false}}}};
    result.constants = {{"ANSWER", 42}};
    result.unsupported = {{"printf", "variadic functions are not implemented"}};
    return result;
}
void reject(std::string_view source, std::string_view message) {
    try { (void)analyze_source(source, module); }
    catch (const DiagnosticError& error) {
        if (std::string_view(error.what()).find(message) != std::string_view::npos) return;
        throw std::runtime_error(std::string("unexpected diagnostic: ") + error.what());
    }
    throw std::runtime_error("invalid foreign source accepted");
}
}
int main() {
    try {
        const auto source = "import c \"api.h\" as c\nimport c \"api.h\" as other\n"
            "@extern(\"C\")\ndef abs(value: i32) -> i32\n"
            "def main() -> None:\n    unsafe:\n        handle: c.Handle* = other.handle()\n"
            "        assert(c.read(handle) == c.ANSWER)\n        print(abs(-1))\n";
        const auto result = analyze_source(source, module);
        if (result.ast.imports.size() != 2 || result.semantics.functions.size() != 8)
            throw std::runtime_error("foreign declarations missing");
        if (format_source(format_source(source)) != format_source(source)) throw std::runtime_error("foreign format is not stable");
        if (!lint_source(source, module).empty()) throw std::runtime_error("foreign declarations produced unused parameter warnings");
        reject("import c \"api.h\" as c\ndef f() -> i32:\n    return c.add(1, 2)\n", "FFI call requires unsafe");
        reject("@extern(\"C\")\ndef abs(x: i32) -> i32\ndef f() -> i32:\n    return abs(-1)\n", "FFI call requires unsafe");
        reject("@extern(\"cpp\")\ndef f() -> i32\n", "C ABI");
        reject("@extern(\"C\")\ndef f[T](x: T) -> T\n", "cannot have type parameters");
        reject("import c \"api.h\" as c\ndef f(x: c.Handle) -> None:\n    return\n", "only usable through a pointer");
        reject("import c \"api.h\" as c\ndef f(p: c.Handle*) -> None:\n    unsafe:\n        value: auto = *p\n", "cannot be dereferenced");
        reject("import c \"api.h\" as c\ndef f() -> None:\n    c: i32 = 1\n", "cannot be shadowed");
        reject("import c \"api.h\" as c\ndef f() -> None:\n    unsafe:\n        c.printf(1)\n", "variadic");
        reject("import c \"a.h\" as c\nimport c \"b.h\" as c\n", "duplicate import alias");
        reject("struct S:\n    value: i32\n@extern(\"C\")\ndef f(value: S) -> None\n", "external parameter");
        try { (void)analyze_source("import c \"api.h\" as c\n"); throw std::runtime_error("missing importer accepted"); }
        catch (const DiagnosticError&) {}
        std::cout << "LLVM-free foreign frontend checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
