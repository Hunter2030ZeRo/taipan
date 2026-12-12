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
    throw std::runtime_error("invalid numeric source accepted: " + source);
}
}
int main() {
    try {
        for (const auto* name : {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "isize", "usize"}) {
            const auto prefix = std::string("def f(a: ") + name + ", b: " + name + ") -> ";
            for (const auto* op : {"+", "-", "*", "//", "%", "&", "|", "^", "<<", ">>"})
                (void)analyze_source(prefix + name + ":\n    return a " + op + " b\n");
            (void)analyze_source(prefix + "f64:\n    return a / b\n");
            (void)analyze_source(std::string("@no_alloc\ndef f(x: f64) -> ") + name + ":\n    return " + name + "(x)\n");
        }
        const auto result = analyze_source("def f() -> u64:\n    return 18446744073709551615\n");
        if (result.semantics.integer_literals.begin()->second != UINT64_MAX) throw std::runtime_error("u64 literal lost bits");
        for (const auto* source : {
            "def f() -> i8:\n    return -128\n", "def f() -> u8:\n    return 255\n",
            "def f() -> i16:\n    return -32768\n", "def f() -> u16:\n    return 65535\n",
            "def f() -> u64:\n    return u64(18446744073709551615)\n",
            "def f() -> i8:\n    return i8(-128.9)\n", "def f() -> u64:\n    return u64(-0.9)\n",
            "def f() -> u8:\n    return u8(300 - 299)\n",
            "def f() -> i8:\n    return i8(-128) % -1\n",
            "def f() -> i8:\n    return 1 << 7\n",
            "def f() -> u8:\n    return u8(1) << 7\n",
            "def f() -> i64:\n    return i64(u32(4294967295))\n",
            "def f() -> None:\n    x: i8 = 127\n    unsafe:\n        pointer: i8* = &x\n        *pointer = 0\n    print(x + 1)\n"}) (void)analyze_source(source);
        for (const auto* expression : {"128", "-129", "127 + 1", "-128 - 1", "64 * 2", "-i8(-128)", "i8(-128) // -1", "i8(128.0)", "i8(-129.0)", "i8(1000 / 1)"})
            reject(std::string("def f() -> i8:\n    return ") + expression + "\n", "out of range");
        for (const auto* expression : {"256", "-1", "255 + 1", "0 - 1", "16 * 16", "u8(i64(256))", "u8(i64(-1))", "u8(0.0 / 0.0)", "u8(1e999)", "u8(1.0 / 0.0)"})
            reject(std::string("def f() -> u8:\n    return ") + expression + "\n", "out of range");
        reject("def f() -> u64:\n    return 18446744073709551616\n", "out of range");
        reject("def f() -> usize:\n    return -1\n", "out of range");
        reject("def f() -> isize:\n    return 9223372036854775808\n", "out of range");
        reject("def f() -> usize:\n    return 18446744073709551615 + 1\n", "overflow");
        reject("def f(x: u64) -> usize:\n    return x\n", "expected usize");
        reject("def f(x: isize) -> i64:\n    return x\n", "expected i64");
        reject("def f(x: isize, y: usize) -> isize:\n    return x + y\n", "expected isize");
        reject("def f(x: usize) -> usize:\n    return x << 64\n", "shift count");
        reject("struct usize:\n    x: i64\n", "reserved type name");
        reject("def f() -> u64:\n    return u64(~0)\n", "out of range");
        reject("def f() -> None:\n    value: auto = 18446744073709551615\n", "out of range for i64");
        reject("def f() -> u64:\n    return 18446744073709551615 + 1\n", "overflow");
        reject("def f() -> i64:\n    return i64(u64(18446744073709551615))\n", "out of range");
        reject("def f() -> u64:\n    return u64(18446744073709551616.0)\n", "out of range");
        reject("def f(x: u64) -> u64:\n    return x << u64(18446744073709551615)\n", "shift count");
        reject("def f(x: i8, y: i16) -> i8:\n    return x + y\n", "expected i8");
        reject("def f() -> u8:\n    return u8(True)\n", "numeric value");
        const std::string formatting = "def f(x:u8)->u64:\n  return u64(x)\n";
        if (format_source(format_source(formatting)) != format_source(formatting)) throw std::runtime_error("numeric formatting changed");
        std::cout << "all integer widths, contextual literals, checked constants and conversions passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
