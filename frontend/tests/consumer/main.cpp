#include <iostream>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

int main() {
    auto result = taipan::analyze_source("def main() -> i32:\n    return 42\n");
    if (result.ast.functions()[0].name != "main"
            || result.ast.function(result.semantics.functions[0].id).name != "main"
            || result.semantics.functions[0].return_type != result.semantics.types.i32()) return 1;
    const auto value = std::get<taipan::AstReturnStmt>(
        result.ast.stmt(result.ast.functions()[0].body[0]).kind).value;
    if (!value || result.semantics.expressions.at(*value).type != result.semantics.types.i32()
            || std::get<taipan::AstIntegerExpr>(result.ast.expr(*value).kind).value != 42) return 1;
    const auto branch = taipan::analyze_source(
        "def f(flag: bool) -> i32:\n    if flag:\n        return 1\n    else:\n        return 2\n");
    if (!std::holds_alternative<taipan::AstIfStmt>(
        branch.ast.stmt(branch.ast.functions()[0].body[0]).kind)) return 1;
    const auto none = taipan::analyze_source("def f() -> None:\n    return\n");
    if (none.semantics.functions[0].return_type != none.semantics.types.void_type()
            || std::get<taipan::AstReturnStmt>(none.ast.stmt(none.ast.functions()[0].body[0]).kind).value) return 1;
    try {
        (void)taipan::analyze_source("def main() -> i32:\n    return missing\n");
    } catch (const taipan::DiagnosticError& error) {
        if (error.kind != taipan::DiagnosticKind::Semantic
                || std::string(error.what()).find("unknown local") == std::string::npos
                || error.span.start != 30 || error.span.end != 37) return 1;
        std::cout << "independent frontend consumer passed\n";
        return 0;
    }
    return 1;
}
