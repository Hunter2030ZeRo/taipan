#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start <= error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid source accepted: " + source);
}
}

int main() {
    try {
        using namespace taipan;
        const std::string source =
            "@follows(Sum, Factory)\nstruct Point:\n    x: i32\n    y: i32\n"
            "    @inline\n    def sum(self) -> i32:\n        return self.x + self.y\n"
            "    def make(a: i32, b: i32) -> Self:\n        return Point(a, b)\n"
            "proto Sum:\n    def sum(self) -> i32\n"
            "proto Factory:\n    def make(x: i32, y: i32) -> Self\n"
            "def main() -> None:\n    p: Point = Point(y=2, x=1)\n    print(p.sum())\n"
            "    print(Point.make(3, 4).x)\n";
        const auto result = analyze_source(source);
        require(result.ast.structures().size() == 1 && result.ast.protocols().size() == 2,
                "declaration arenas lost");
        require(result.semantics.conformances.size() == 2, "follows is not a semantic relation");
        const auto& attribute = result.ast.structures()[0].attributes[0];
        require(attribute.arguments.size() == 2
                && source.substr(attribute.span.start, attribute.span.end - attribute.span.start)
                    == "@follows(Sum, Factory)\n", "attribute arguments or span lost");
        (void)analyze_source("@follows(P)\n@follows(Q,)\nstruct A:\n    def f(self) -> None:\n        return\n"
                            "proto P:\n    def f(self) -> None\nproto Q:\n    def f(self) -> None\n");
        reject("@follows[P]\nstruct A:\n    x: i32\n", "attribute arguments use parentheses");
        reject("@follows(P]\nstruct A:\n    x: i32\n", "unmatched closing delimiter");
        reject("@follows(P\nstruct A:\n    x: i32\n", "unclosed delimiter");
        const auto& structure = result.semantics.structures[0];
        require(result.semantics.types.get(structure.type).kind == TypeKind::Struct
                && result.semantics.types.is_copy_value(structure.type), "nominal value type lost");
        require(structure.fields.size() == 2 && structure.methods.size() == 2,
                "struct members lost");
        require(result.ast.functions()[0].owner == AstStructId{0}
                && result.semantics.functions[0].id == AstFunctionId{0}, "method identity changed");
        const auto& main = result.ast.functions().back();
        const auto initializer = std::get<AstVariableStmt>(result.ast.stmt(main.body[0]).kind).initializer;
        require(result.semantics.constructors.at(initializer).fields == std::vector<std::uint32_t>{1, 0},
                "keyword constructor did not retain source evaluation order");
        const auto& expression = result.ast.expr(initializer);
        require(source.substr(expression.span.start, expression.span.end - expression.span.start) == "Point(y=2, x=1)",
                "constructor span lost");
        (void)analyze_source("struct A:\n    b: B\nstruct B:\n    x: i32\n");
        (void)analyze_source("struct A:\n    x: i32\n    def copy(self) -> Self:\n        return self\n");
        (void)analyze_source("struct A:\n    def value(self) -> i32:\n        return 1\n"
                            "def f() -> None:\n    a: A = A()\n    print(a.value())\n");
        const std::string point = "struct Point:\n    x: i32\n    y: i32\n";
        reject(point + "def f() -> None:\n    p: Point = Point(1)\n", "every field exactly once");
        reject(point + "def f() -> None:\n    p: Point = Point(x=1, x=2)\n", "duplicate constructor field");
        reject(point + "def f() -> None:\n    p: Point = Point(x=1, z=2)\n", "unknown constructor field");
        reject(point + "def f() -> None:\n    p: Point = Point(x=1, 2)\n", "positional argument follows");
        reject(point + "def f() -> None:\n    p: Point = Point(1, True)\n", "expected i32");
        reject(point + "def f() -> None:\n    p: Point = Point(1, 2)\n    print(p.z)\n", "unknown field");
        reject(point + "def f() -> None:\n    print(Point.x)\n", "unknown local");
        reject("struct A:\n    x: i32\nstruct A:\n    y: i32\n", "duplicate type declaration");
        reject("struct A:\n    x: i32\nproto A:\n    def f(self) -> None\n", "duplicate type declaration");
        reject("struct i32:\n    x: i32\n", "reserved type name");
        reject("struct A:\n    x: i32\ndef A() -> None:\n    return\n", "conflicts with type");
        reject("struct A:\n    x: i32\n    x: i32\n", "duplicate struct member");
        reject("struct A:\n    x: i32\n    def x(self) -> i32:\n        return 1\n", "duplicate struct member");
        reject("struct A:\n    x: None\n", "scalar-only value struct");
        reject("struct A:\n    x: A\n", "recursive value struct layout");
        reject("struct A:\n    x: B\nstruct B:\n    y: A\n", "recursive value struct layout");
        reject("struct A:\n    x: Missing\n", "unknown type");
        reject("proto P:\n    def f(self) -> None\nstruct A:\n    x: P\n", "not a concrete value type");
        reject("proto P:\n    def f(self) -> None\ndef f() -> None:\n    P()\n", "cannot be instantiated");
        reject("proto P:\n    def f(self) -> None\n    def f(self) -> None\n", "duplicate proto requirement");
        reject("proto P:\n    x: i32\n", "signatures only");
        reject("proto P:\n    def f(self) -> None:\n        return\n", "default implementations");
        reject("@follows(P)\nstruct A:\n    x: i32\nproto P:\n    def f(self) -> None\n", "missing proto requirement");
        reject("@follows(P)\nstruct A:\n    def f(self) -> i32:\n        return 1\nproto P:\n    def f(self) -> None\n", "signature mismatch");
        reject("@follows(P)\nstruct A:\n    def f(x: i64) -> None:\n        return\nproto P:\n    def f(x: i32) -> None\n", "signature mismatch");
        reject("@follows(P)\nstruct A:\n    def f(x: A) -> None:\n        return\nproto P:\n    def f(self) -> None\n", "signature mismatch");
        reject("@follows(Missing)\n" + point, "known proto name");
        reject("@follows(1)\n" + point, "known proto name");
        reject("@follows()\n" + point, "requires a proto name");
        reject("@follows(P, P)\nstruct A:\n    def f(self) -> None:\n        return\nproto P:\n    def f(self) -> None\n", "duplicate proto conformance");
        reject("struct A:\n    def f(self: i32) -> None:\n        return\n", "expected A");
        reject("struct A:\n    def f(x: i32, self: A) -> None:\n        return\n", "first method parameter");
        const auto mutation = analyze_source(
            "struct A:\n    x: i32\n    def relay(self) -> None:\n        self.change()\n"
            "    def change(self) -> None:\n        self.x = 1\n"
            "    def replace(self) -> None:\n        self = A(2)\n"
            "    def read(self) -> i32:\n        return self.x\n"
            "def f(a: A) -> None:\n    a.relay()\n    a.x = 3\n");
        require(mutation.semantics.functions[0].mutates_receiver
                && mutation.semantics.functions[1].mutates_receiver
                && mutation.semantics.functions[2].mutates_receiver
                && !mutation.semantics.functions[3].mutates_receiver
                && !mutation.semantics.functions[4].mutates_receiver
                && mutation.semantics.receiver_writes.size() == 2
                && mutation.semantics.field_assignments.size() == 2,
                "receiver write effects or frontend places lost");
        reject(point + "def f() -> None:\n    Point(1, 2).x = 3\n", "local or parameter root");
        reject(point + "def f(p: Point) -> None:\n    p.x = True\n", "expected i32");
        reject("struct A:\n    x: i32\n    def f(self) -> None:\n        self.x = 1\n"
               "def g() -> None:\n    A(0).f()\n", "local or parameter receiver");
        reject("struct A:\n    x: i32\n    def f(self, n: i32) -> i32:\n        self.x = n\n        return n\n"
               "def g(a: A) -> None:\n    a.f(a.f(1))\n", "overlapping receiver mutation");
        reject("struct A:\n    x: i32\n    def f(self) -> None:\n        return\ndef g() -> None:\n    A.f()\n", "instance methods require");
        reject("struct A:\n    x: i32\n    def f() -> None:\n        return\ndef g(a: A) -> None:\n    a.f()\n", "associated functions require");
        reject("struct A:\n    x: i32\ndef f(a: A) -> None:\n    a.missing()\n", "unknown struct method");
        reject("def f(x: i32) -> None:\n    return\ndef g() -> None:\n    f(x=1)\n", "named arguments currently");
        reject("class A:\n    x: i32\n", "not supported");
        std::cout << "struct declarations, constructors, methods and proto contracts passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
