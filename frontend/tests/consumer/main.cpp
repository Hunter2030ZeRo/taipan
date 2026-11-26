#include <iostream>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

int main() {
    const taipan::ModuleOptions modules{"/virtual/main.tp", [](const taipan::ModuleRequest&) {
        return taipan::ModuleSource{"/virtual/math.tp", "def value() -> i32:\n    return 42\n"};
    }};
    const auto imported = taipan::analyze_source("import math\ndef f() -> i32:\n    return math.value()\n", {}, modules);
    if (imported.sources.files.size() != 2 || imported.semantics.functions.size() != 2) return 1;
    const auto character = taipan::analyze_source("def c() -> char:\n    return '가'\n");
    if (character.semantics.functions[0].return_type != character.semantics.types.character()) return 1;
    auto result = taipan::analyze_source("def calc() -> i32:\n    return 42\n");
    const auto aggregate = taipan::analyze_source(
        "struct Document:\n    name: str\n    data: Buffer\n"
        "def get(value: Document) -> Buffer:\n    return value.data\n");
    if (!aggregate.semantics.types.has_mutable_resource(aggregate.semantics.structures[0].type)) return 1;
    const auto native_resource = taipan::analyze_source(
        "@resource(release)\nstruct R:\n    number: i32\n"
        "def release(value: R) -> None:\n    return\n"
        "@reads(pointer)\n@noescape(pointer)\n@extern(\"C\")\ndef inspect(pointer: i32*) -> i32\n");
    if (!native_resource.semantics.types.is_resource(native_resource.semantics.structures[0].type)
            || !native_resource.semantics.functions[1].foreign_contracts[0].noescape) return 1;
    if (result.ast.functions()[0].name != "calc"
            || result.ast.function(result.semantics.functions[0].id).name != "calc"
            || result.semantics.functions[0].return_type != result.semantics.types.i32()) return 1;
    const auto value = std::get<taipan::AstReturnStmt>(
        result.ast.stmt(result.ast.functions()[0].body[0]).kind).value;
    if (!value || result.semantics.expressions.at(*value).type != result.semantics.types.i32()
            || std::get<taipan::AstIntegerExpr>(result.ast.expr(*value).kind).text != "42") return 1;
    const auto branch = taipan::analyze_source(
        "def f(flag: bool) -> i32:\n    if flag:\n        return 1\n    else:\n        return 2\n");
    if (!std::holds_alternative<taipan::AstIfStmt>(
        branch.ast.stmt(branch.ast.functions()[0].body[0]).kind)) return 1;
    const auto none = taipan::analyze_source("def f() -> None:\n    return\n");
    if (none.semantics.functions[0].return_type != none.semantics.types.void_type()
            || std::get<taipan::AstReturnStmt>(none.ast.stmt(none.ast.functions()[0].body[0]).kind).value) return 1;
    const auto assigned = taipan::analyze_source(
        "def update(x: i32) -> i32:\n    x = x + 1\n    return x\n");
    if (assigned.semantics.assignments.size() != 1
            || !std::holds_alternative<taipan::AstAssignStmt>(
                assigned.ast.stmt(assigned.ast.functions()[0].body[0]).kind)) return 1;
    const auto logic = taipan::analyze_source(
        "def f(a: bool, b: bool) -> bool:\n"
        "    if a and not b:\n        return True\n"
        "    elif a or b:\n        return b\n    else:\n        return False\n");
    const auto& condition = std::get<taipan::AstIfStmt>(
        logic.ast.stmt(logic.ast.functions()[0].body[0]).kind);
    if (logic.semantics.expressions.at(condition.condition).type != logic.semantics.types.boolean()
            || condition.no.size() != 1
            || !std::holds_alternative<taipan::AstIfStmt>(logic.ast.stmt(condition.no[0]).kind)) return 1;
    const auto loop = taipan::analyze_source(
        "def count(n: i32) -> i32:\n    i: i32 = 0\n"
        "    while i < n:\n        i = i + 1\n    return i\n");
    const auto& loop_stmt = std::get<taipan::AstWhileStmt>(
        loop.ast.stmt(loop.ast.functions()[0].body[1]).kind);
    if (loop.semantics.expressions.at(loop_stmt.condition).type != loop.semantics.types.boolean()
            || loop_stmt.body.size() != 1 || loop.semantics.assignments.size() != 1) return 1;
    try {
        const auto structure = taipan::analyze_source(
            "proto P:\n    def value(self) -> i32\n@follows(P)\nstruct A:\n"
            "    x: i32\n    def value(self) -> i32:\n        return self.x\n");
        if (structure.semantics.conformances.size() != 1 || structure.semantics.structures.size() != 1) return 1;
        const auto mutation = taipan::analyze_source(
            "struct Counter:\n    value: i32\n    def advance(self) -> None:\n        self.value = self.value + 1\n"
            "def f(c: Counter) -> None:\n    c.advance()\n");
        if (!mutation.semantics.functions[0].mutates_receiver
                || mutation.semantics.functions[0].parameters[0].access != taipan::AccessMode::InOut
                || mutation.semantics.field_assignments.size() != 1
                || mutation.semantics.receiver_writes.size() != 1) return 1;
        const auto resource = taipan::analyze_source(
            "def mutate(b: Buffer) -> None:\n    b.write(0, 1)\n"
            "def read(b: Buffer) -> u32:\n    return b.read(0)\n");
        if (resource.semantics.types.is_copy_value(resource.semantics.types.buffer())
                || resource.semantics.functions[0].parameters[0].access != taipan::AccessMode::InOut
                || resource.semantics.functions[1].parameters[0].access != taipan::AccessMode::Let) return 1;
        (void)taipan::analyze_source("def calc() -> i32:\n    return missing\n");
    } catch (const taipan::DiagnosticError& error) {
        if (error.kind != taipan::DiagnosticKind::Semantic
                || std::string(error.what()).find("unknown local") == std::string::npos
                || error.span.start != 30 || error.span.end != 37) return 1;
        std::cout << "independent frontend consumer passed\n";
        return 0;
    }
    return 1;
}
