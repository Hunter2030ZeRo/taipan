#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "analysis/memory.hpp"
#include "driver/driver.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
const std::string types = R"(struct Pair:
    name: str
    left: Buffer
    right: Buffer
    def get(self) -> Buffer:
        return self.left
    def replace(self) -> Buffer:
        self.left = Buffer(1)
        return self.left
def make() -> Pair:
    return Pair("name", Buffer(1), Buffer(1))
def touch(value: Pair) -> None:
    value.left.write(0, 3)
def read_right(value: Pair) -> u32:
    return value.right.read(0)
)";
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void reject(const std::string& source, const char* expected) {
    try { (void)compile(source, OutputKind::Check); }
    catch (const DiagnosticError& error) { require(std::string_view(error.what()).find(expected) != std::string_view::npos, error.what()); return; }
    throw std::runtime_error("conflicting aggregate program accepted");
}
}
int main() {
    try {
        (void)compile(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a\n    touch(a)\n    print(read_right(b))\n", OutputKind::Check);
        (void)compile(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a\n    a.left = Buffer(1)\n    a.left.write(0, 3)\n    print(b.left.read(0))\n", OutputKind::Check);
        (void)compile(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a.get()\n    a = make()\n    print(b.read(0))\n", OutputKind::Check);
        reject(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a\n    a.left.write(0, 3)\n    print(b.left.read(0))\n", "live aggregate field");
        reject(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a.get()\n    a.left.write(0, 3)\n    print(b.read(0))\n", "live aggregate field");
        reject(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a.replace()\n    b.write(0, 3)\n    print(a.left.read(0))\n", "live aggregate field");
        reject(types + "def f() -> None:\n    a: auto = make()\n    b: auto = a\n    touch(a)\n    print(b.left.read(0))\n", "live aggregate field");
        reject(types + "def f() -> None:\n    same: auto = Buffer(1)\n    a: auto = Pair(\"name\", same, same)\n    touch(a)\n    print(a.right.read(0))\n", "live aggregate field");
        const auto front = analyze_source(types);
        const auto facts = analyze_memory(lower_tir(front.ast, front.semantics));
        require(!facts.functions[0].resource_returns.empty() && facts.functions[0].resource_returns[0].parameter_fields == std::vector<std::uint32_t>{1}, "getter return dependency missing");
        const auto inherited = analyze_source("@no_alloc\ndef identity(value: Buffer) -> Buffer:\n    return value\n");
        (void)plan_memory(lower_tir(inherited.ast, inherited.semantics), analyze_memory(lower_tir(inherited.ast, inherited.semantics)));
        std::cout << "managed aggregate fields, return origins and mutation conflicts passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
