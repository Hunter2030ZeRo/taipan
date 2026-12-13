#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool condition, const char *message) { if (!condition) throw std::runtime_error(message); }
void reject(const std::string& source, const char *message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid value program accepted");
}
}

int main() {
    try {
        using namespace taipan;
        const auto result = analyze_source(
            "def f() -> None:\n"
            "    a: f32 = 1.25e-3\n    b: auto = .5\n    c: auto = f32(b)\n"
            "    d: auto = f64(a)\n    text: auto = \"가🙂\\0\"\n"
            "    saved: auto = text\n    text = text.upper()\n"
            "    folded: auto = text.casefold()\n    alpha: auto = folded.isalpha()\n"
            "    size: auto = len(text)\n    part: auto = text[-1]\n"
            "    slice: auto = text[::-1]\n    found: auto = text.find(\"🙂\", 0, 2)\n"
            "    repeated: auto = 2 * text\n    changed: auto = text.replace(\"가\", \"나\", 1)\n"
            "    cleaned: auto = text.strip(\"가\")\n    print(a + 1)\n"
            "    starts: auto = text.startswith(\"가\", -3)\n    ends: auto = text.endswith(\"🙂\", 0, -1)\n"
            "    occurrences: auto = text.count(\"가\")\n"
            "    trimmed: auto = text.lstrip().rstrip(\"\\0\").remove(\"가\").remove(\"🙂\")\n"
            "def borrow(text: str) -> str:\n    return text\n");
        const auto& model = result.semantics;
        for (const auto& [id, info] : model.variables) {
            const auto& name = std::get<AstVariableStmt>(result.ast.stmt(id).kind).name;
            const auto expected = name == "a" || name == "c" ? model.types.f32()
                : name == "b" || name == "d" ? model.types.f64()
                : name == "starts" || name == "ends" || name == "alpha" ? model.types.boolean()
                : name == "size" || name == "found" || name == "occurrences" ? model.types.i64() : model.types.string();
            require(info.type == expected, "wrong str or float inference");
        }
        require(model.functions.back().parameters.front().access == AccessMode::Let, "str parameter is not read-only");
        (void)analyze_source(
            "def parts(s: str) -> Vec[str]:\n    return s.split(maxsplit=1, sep=\":\")\n"
            "def last(s: str) -> i64:\n    return s.rfind(\"x\", -5)\n"
            "def join(s: str) -> str:\n    return \" \".join(s.rsplit(None, 1))\n"
            "def lines(s: str) -> Vec[str]:\n    return s.splitlines(keepends=True)\n");
        const auto formatted = format_source("def f()->None:\n  x:f32=.5e-2\n  s:auto=\"가\"\n  print(s[-1::-2])\n");
        require(formatted.find("s[-1::-2]") != std::string::npos && format_source(formatted) == formatted, "slice formatting changed meaning");
        (void)analyze_source("def f() -> f32:\n    return 1.\n");
        (void)analyze_source("def f() -> f64:\n    return 1.e3\n");
        (void)analyze_source("def f() -> None:\n    print(1.0 / 0.0)\n    print(\"a\" < \"b\")\n");
        reject("def f() -> None:\n    x: f32 = 1.0\n    y: f64 = 1.0\n    print(x + y)\n", "expected f32");
        reject("def f() -> None:\n    x: auto = 1.0\n    x = True\n", "expected f64");
        reject("def f() -> None:\n    x: i32 = 1.0\n", "expected i32");
        reject("def f() -> None:\n    print(f64(True))\n", "numeric value");
        reject("def f() -> None:\n    print(len(1))\n", "len requires");
        reject("def f() -> None:\n    x: auto = 1e+\n", "exponent requires digits");
        reject("def f() -> None:\n    s: str = \"a\"\n    print(s[True])\n", "expected i64");
        reject("def f() -> None:\n    s: str = \"a\"\n    print(s[::0])\n", "step must not be zero");
        reject("def f() -> None:\n    s: str = \"a\"\n    s[0] = \"b\"\n", "strings are immutable");
        reject("def f() -> None:\n    print(\"a\" - \"b\")\n", "invalid binary operand type");
        reject("def f() -> None:\n    print(\"a\".upper(1))\n", "takes no arguments");
        reject("def f() -> None:\n    print(\"a\".isalpha(1))\n", "takes no arguments");
        reject("def f() -> None:\n    print(\"a\".isdecimal(x=1))\n", "takes no arguments");
        reject("def f() -> None:\n    print(\"a\".casefold(1))\n", "takes no arguments");
        reject("def f() -> str:\n    return \"a\".isnumeric()\n", "expected str");
        reject("def f() -> None:\n    print(\"a\".find())\n", "one to three");
        reject("def f() -> None:\n    print(\"a\".count(\"x\", 0, 1, 2))\n", "one to three");
        reject("def f() -> None:\n    print(\"a\".startswith('a'))\n", "expected str");
        reject("def f() -> None:\n    print(\"a\".endswith(\"a\", False))\n", "expected i64");
        reject("def f() -> None:\n    print(\"a\".count(\"a\", start=0))\n", "positional");
        reject("def f() -> None:\n    print(\"a\".remove())\n", "one argument");
        reject("def f() -> None:\n    print(\"a\".remove(\"a\", 1))\n", "one argument");
        reject("def f() -> None:\n    print(\"a\".remove('a'))\n", "expected str");
        reject("def f() -> None:\n    print(\"a\".remove(sub=\"a\"))\n", "positional");
        reject("def f() -> None:\n    print(\"a\".removeprefix(\"a\"))\n", "startswith");
        reject("def f() -> None:\n    print(\"a\".removesuffix(\"a\"))\n", "endswith");
        reject("def f() -> None:\n    print(\"a\".lstrip(False))\n", "expected str");
        reject("def f() -> None:\n    print(\"a\".rstrip(\"a\", \"b\"))\n", "zero or one");
        reject("def f() -> None:\n    print(\"a\".replace(\"a\"))\n", "two or three");
        reject("def f() -> None:\n    print(\"a\".rfind())\n", "one to three");
        reject("def f() -> None:\n    x: auto = \"a\".split(\"\")\n", "empty separator");
        reject("def f() -> None:\n    x: auto = \"a\".split(\" \", 1, 2)\n", "up to two");
        reject("def f() -> None:\n    x: auto = \"a\".split(False)\n", "expected str");
        reject("def f() -> None:\n    x: auto = \"a\".rsplit(None, True)\n", "expected i64");
        reject("def f() -> None:\n    x: auto = \"a\".split(\"x\", sep=\"y\")\n", "repeated");
        reject("def f() -> None:\n    x: auto = \"a\".split(maxsplit=2, \"x\")\n", "positional");
        reject("def f() -> None:\n    x: auto = \"a\".splitlines(\"x\")\n", "expected bool");
        reject("def f() -> None:\n    x: auto = \"a\".join(Vec[i32]())\n", "expected Vec[str]");
        reject("def f() -> None:\n    print(\"a\".unknown())\n", "unknown str method");
        reject("def __taipan_str_free(x: i64) -> None:\n    return\ndef f() -> str:\n    return \"a\"\n", "runtime symbol conflicts");
        reject(std::string("def f() -> None:\n    s: str = \"") + char(0xff) + "\"\n", "valid UTF-8");
        require(lint_source("def f(s: str) -> None:\n    print(s[0])\n").empty(), "str index lost lint reads");
        std::cout << "string and floating frontend checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
