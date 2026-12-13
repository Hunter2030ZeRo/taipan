#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

using namespace taipan;
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject(const std::string& source, std::string_view message) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        require(std::string_view(error.what()).find(message) != std::string_view::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid builtin diagnostic span");
        return;
    }
    throw std::runtime_error("invalid builtin accepted: " + source);
}
}

int main() {
    try {
        const auto result = analyze_source(R"(def f(values: Array[i32, 3], view: Slice[i32], buffer: Buffer, text: str, x: i32) -> None:
    magnitude: auto = abs(x)
    smallest: auto = min(x, 3, -1)
    largest: auto = max(values)
    total: auto = sum(values)
    start: auto = sum(view, start=2)
    yes: auto = all(values)
    some: auto = any(view)
    truth: auto = bool(buffer)
    integer: auto = int(True)
    real: auto = float(False)
    point: auto = ord(text)
    character: auto = chr(44032)
    length: auto = len(buffer)
    print(str())
    print(str(None))
    print(str(text))
    print(str(x))
    print(str(1.5))
    print(str(True))
    print(hex(x) + oct(x) + bin(x))
    print(bool(None))
    print(bool(text))
    print(bool(values))
    print(bool(view))
    print(bool('\0'))
    print(bool())
    print(int())
    print(float())
    print(all([]))
    print(any([]))
    print(sum([]))
    print(sum([], start=f32(1)))
    print(min('a', 'z'))
    print(max(f32(1), 2.0))
    print(abs(1.5))
    print(len([]))
    print(bool([]))
)");
        for (const auto& [id, info] : result.semantics.variables) {
            const auto& name = std::get<AstVariableStmt>(result.ast.stmt(id).kind).name;
            const auto& types = result.semantics.types;
            const auto expected = name == "yes" || name == "some" || name == "truth" ? types.boolean()
                : name == "integer" || name == "point" || name == "length" ? types.i64()
                : name == "real" ? types.f64() : name == "character" ? types.string() : types.i32();
            require(info.type == expected, "wrong builtin result inference");
        }
        for (const auto* type : {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64"}) {
            const auto header = std::string("def f(x: ") + type + ", values: Array[" + type + ", 3], v: Vec[" + type + "]) -> " + type + ":\n";
            for (const auto* expression : {"abs(x)", "min(x, 1)", "max(values)", "sum(values, 1)", "min(v)", "max(v)", "sum(v, start=1)"})
                (void)analyze_source(header + "    return " + expression + "\n");
        }
        (void)analyze_source("def f() -> i32:\n    return min(1, 2)\n");
        (void)analyze_source("def f() -> i8:\n    return abs(-127)\n");
        (void)analyze_source("def abs(value: i64) -> bool:\n    return True\ndef f() -> bool:\n    return abs(1)\n");
        (void)analyze_source("struct int:\n    value: i64\ndef f() -> int:\n    return int(1)\n");
        (void)analyze_source("def f() -> i8:\n    values: Array[i8, 2] = [127, 1]\n    values[0] = 0\n    return sum(values)\n");
        (void)analyze_source("def f(flag: bool) -> i8:\n    values: Array[i8, 2] = [127, 1]\n    if flag:\n        values[0] = 0\n    return sum(values)\n");
        const auto pointer_loop = analyze_source(R"(def f() -> None:
    values: Array[i64, 1] = [1]
    iteration: i64 = 0
    while iteration < 2:
        for value in range(0, 1, sum(values)):
            print(value)
        unsafe:
            pointer: Array[i64, 1]* = &values
            *pointer = [0]
        iteration = iteration + 1
)");
        require(pointer_loop.semantics.ranges.size() == 1 && pointer_loop.semantics.ranges.begin()->second.check_step,
                "address-taken array initializer suppressed a range step check");
        for (const auto* expression : {"abs(i8(-128))", "abs(-9223372036854775808)", "sum([i8(127), i8(1)])", "sum([i8(126)], 2)", "int(u64(18446744073709551615))", "int(1e999)", "i8(min(128, 200))", "i8(max(128, 1))", "i8(int(True) + 127)", "i8(int(bool(1)) + 127)", "i8(float(True) + 127.0)"})
            reject(std::string("def f() -> None:\n    print(") + expression + ")\n", "out of range");
        for (const auto* expression : {"chr(-1)", "chr(55296)", "chr(1114112)", "chr(u64(18446744073709551615))", "ord(\"\")", "ord(\"ab\")", "ord(\"é\")"})
            reject(std::string("def f() -> None:\n    print(") + expression + ")\n", "Unicode scalar");
        (void)analyze_source("def hex(x: bool) -> bool:\n    return x\ndef f() -> bool:\n    return hex(False)\n");
        reject("def f() -> None:\n    print(str(1, 2))\n", "zero or one");
        reject("def f() -> None:\n    print(str(Buffer(1)))\n", "str requires");
        reject("def f() -> None:\n    print(str(value=1))\n", "named arguments");
        for (const auto* expression : {"bin()", "oct(1, 2)", "hex(2.5)", "bin(True)", "oct('a')", "hex(\"a\")"})
            reject(std::string("def f() -> None:\n    print(") + expression + ")\n", "integer");
        reject("def f() -> None:\n    print(abs(True))\n", "numeric");
        reject("def f() -> None:\n    print(min())\n", "Array, Slice or Vec");
        reject("def f() -> None:\n    print(min(1))\n", "Array, Slice or Vec");
        reject("def f() -> None:\n    print(min([]))\n", "non-empty");
        reject("def f() -> None:\n    empty: Array[i32, 0] = []\n    print(max(empty))\n", "non-empty");
        reject("def f(x: i32, y: i64) -> None:\n    print(min(x, y))\n", "expected i32");
        reject("def f() -> None:\n    print(sum([True, False]))\n", "numeric elements");
        reject("def f() -> None:\n    print(sum([1], start=2, other=3))\n", "named arguments");
        reject("def f() -> None:\n    print(abs(value=1))\n", "named arguments");
        reject("def f() -> None:\n    print(int(\"not a number\"))\n", "invalid numeric string");
        reject("def f() -> None:\n    print(float('1'))\n", "numeric");
        reject("def f() -> None:\n    print(chr(True))\n", "integer Unicode");
        reject("def f() -> None:\n    print(ord(65))\n", "one-scalar");
        reject("struct Box:\n    value: i32\ndef f(box: Box) -> bool:\n    return bool(box)\n", "bool requires");
        reject("def f() -> None:\n    abs: i64 = 1\n    print(abs(1))\n", "direct function call");
        reject("def f() -> None:\n    if 1:\n        return\n", "integer type context");
        reject("def f() -> int:\n    return 1\n", "unknown type");
        reject("def f() -> float:\n    return 1.0\n", "unknown type");
        const std::string formatting = "def f()->None:\n  print(sum([1,2],start=3))\n";
        require(format_source(format_source(formatting)) == format_source(formatting), "builtin formatting is unstable");
        std::cout << "builtin typing, inference, constants, keyword start and shadowing passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
