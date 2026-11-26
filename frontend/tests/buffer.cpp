#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start <= error.span.end && error.span.end <= source.size(), "invalid Buffer diagnostic span");
        return;
    }
    throw std::runtime_error("invalid Buffer source accepted");
}
}
int main() {
    try {
        using namespace taipan;
        const auto result = analyze_source(
            "def forward(b: Buffer) -> None:\n    change(b)\n"
            "def change(b: Buffer) -> None:\n    b.write(0, 255)\n"
            "def observe(b: Buffer) -> u32:\n    return b.read(0)\n"
            "def make(n: i64) -> Buffer:\n    return Buffer(n)\n"
            "def main() -> None:\n    b: Buffer = make(2)\n    forward(b)\n    print(observe(b))\n    print(b.length())\n");
        require(!result.semantics.types.is_copy_value(result.semantics.types.buffer()), "Buffer unexpectedly Copy");
        require(result.semantics.functions[0].parameters[0].access == AccessMode::InOut
                && result.semantics.functions[1].parameters[0].access == AccessMode::InOut
                && result.semantics.functions[2].parameters[0].access == AccessMode::Let,
                "Buffer parameter access inference lost");
        reject("def f() -> None:\n    b: Buffer = Buffer(-1)\n", "size must not be negative");
        reject("def f() -> None:\n    b: Buffer = Buffer()\n", "one size argument");
        reject("def f() -> None:\n    b: Buffer = Buffer(True)\n", "expected i64");
        reject("def f(b: Buffer) -> None:\n    b.write(0, 256)\n", "between 0 and 255");
        reject("def f(b: Buffer) -> None:\n    b.write(0, -1)\n", "out of range");
        reject("def f(b: Buffer) -> None:\n    b.read()\n", "argument count");
        reject("def f(b: Buffer) -> None:\n    b.copy()\n", "unknown Buffer method");
        const auto aggregate = analyze_source("struct A:\n    data: Buffer\n");
        require(aggregate.semantics.types.is_resource(aggregate.semantics.structures[0].type), "Buffer field ownership was lost");
        reject("struct Buffer:\n    value: i32\n", "reserved type name");
        reject("def Buffer() -> None:\n    return\n", "conflicts with type");
        reject("def __taipan_buffer_free() -> None:\n    return\ndef f() -> Buffer:\n    return Buffer(1)\n", "runtime symbol conflicts");
        std::cout << "Buffer type, builtin signatures and inferred frontend access passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
