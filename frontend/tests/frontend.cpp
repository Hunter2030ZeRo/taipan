#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include "taipan/frontend.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void reject(const std::string& source, taipan::DiagnosticKind kind,
            const char* message) {
    try {
        (void)taipan::analyze_source(source);
    } catch (const taipan::DiagnosticError& error) {
        require(error.kind == kind, "wrong diagnostic phase");
        require(std::string(error.what()).find(message) != std::string::npos,
                error.what());
        require(error.span.start <= error.span.end && error.span.end <= source.size(),
                "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid frontend input accepted");
}

}

int main() {
    try {
        using namespace taipan;
        const std::string source =
            "def calc() -> i32:\n    x: i32 = add(20, 22)\n    return x\n\n"
            "def add(a: i32, b: i32) -> i32:\n    return a + b\n";
        const auto tokens = Lexer(source).lex();
        const auto ast = Parser(tokens).parse();
        const auto semantics = Semantic(ast).analyze();
        require(ast.functions().size() == 2 && semantics.functions.size() == 2,
                "direct stage API failed");

        auto result = analyze_source(source);
        require(result.ast.functions()[0].name == "calc", "AST name lost");
        const auto& model = result.semantics;
        require(result.ast.function(model.functions[1].id).name == "add",
                "semantic function identity lost");
        const auto& main = result.ast.function(model.functions[0].id);
        require(model.types.get(model.functions[0].return_type).kind == TypeKind::I32,
                "return type lost");
        const auto& local = std::get<AstVariableStmt>(result.ast.stmt(main.body[0]).kind);
        const auto& local_info = model.variables.at(main.body[0]);
        const auto& call = std::get<AstCallExpr>(result.ast.expr(local.initializer).kind);
        const auto& callee_info = model.expressions.at(call.callee);
        require(callee_info.function == AstFunctionId{1} && !callee_info.symbol,
                "forward function resolution lost");
        const auto& callee_type = model.types.get(callee_info.type);
        require(callee_type.kind == TypeKind::Function
                && callee_type.parameters == std::vector<TypeId>{model.types.i32(), model.types.i32()}
                && callee_type.result == model.types.i32(), "callee type lost");
        require(model.expressions.at(local.initializer).type == local_info.type
                && local_info.type == model.types.i32(), "local initializer type lost");
        require(call.arguments.size() == 2, "call arguments lost");
        const auto& first = result.ast.expr(call.arguments[0]);
        require(std::get<AstIntegerExpr>(first.kind).text == "20",
                "integer value lost");
        require(source.substr(first.span.start, first.span.end - first.span.start) == "20",
                "source span changed");
        require(result.ast.functions()[0].span.end <= source.size(),
                "AST source span changed");
        require(model.expressions.at(call.arguments[0]).type == model.types.i32()
                && model.expressions.at(call.arguments[1]).type == model.types.i32(),
                "argument type context lost");
        const auto returned = std::get<AstReturnStmt>(result.ast.stmt(main.body[1]).kind).value;
        require(returned && model.expressions.at(*returned).symbol == local_info.symbol
                && !model.expressions.at(*returned).function
                && model.expressions.at(*returned).type == local_info.type,
                "local resolution lost");
        const auto& add = result.ast.functions()[1];
        const auto sum_id = std::get<AstReturnStmt>(result.ast.stmt(add.body[0]).kind).value;
        require(sum_id.has_value(), "return value lost");
        const auto& sum = std::get<AstBinaryExpr>(result.ast.expr(*sum_id).kind);
        require(model.expressions.at(sum.lhs).symbol == model.functions[1].parameters[0].symbol
                && model.expressions.at(sum.rhs).symbol == model.functions[1].parameters[1].symbol,
                "parameter resolution lost");
        require(local_info.symbol == SymbolId{0}
                && model.functions[1].parameters[0].symbol == SymbolId{1}
                && model.functions[1].parameters[1].symbol == SymbolId{2},
                "symbol order changed");
        require(model.expressions.size() == 8 && model.variables.size() == 1,
                "semantic annotations incomplete");
        const auto& callee_span = result.ast.expr(call.callee).span;
        require(source.substr(callee_span.start, callee_span.end - callee_span.start) == "add",
                "callee span changed");
        const auto& parameter_span = add.parameters[0].span;
        require(source.substr(parameter_span.start, parameter_span.end - parameter_span.start) == "a: i32",
                "parameter span changed");

        auto owned = analyze_source(std::string("def retained() -> i32:\n    return 42\n"));
        auto moved = std::move(owned);
        require(moved.ast.functions()[0].name == "retained"
                && moved.ast.function(moved.semantics.functions[0].id).name == "retained",
                "frontend result depends on source lifetime");

        const auto printed = analyze_source("def calc() -> i32:\n    print(42)\n    return 0\n");
        const auto print_id = std::get<AstExprStmt>(printed.ast.stmt(printed.ast.functions()[0].body[0]).kind).value;
        const auto& print_call = std::get<AstCallExpr>(printed.ast.expr(print_id).kind);
        const auto& builtin = printed.semantics.expressions.at(print_call.callee);
        require(builtin.builtin == BuiltinId::Print && !builtin.function && !builtin.symbol,
                "print was not resolved as builtin");
        require(printed.semantics.expressions.at(print_id).type == printed.semantics.types.void_type(),
                "print unexpectedly returns a value");
        require(printed.semantics.expressions.at(print_call.arguments[0]).type == printed.semantics.types.i64(),
                "print literal context lost");
        const std::string string_source =
            "def calc() -> i32:\n    print(\"don't \\\"quote\\\" # \\\\ A\\0B\")\n    return 0\n";
        const auto string_tokens = Lexer(string_source).lex();
        bool found_string = false;
        for (const auto& token : string_tokens) {
            if (token.kind == TokenKind::String) {
                found_string = true;
                require(string_source.substr(token.span.start, token.span.end - token.span.start) == token.text,
                        "string token text or source span changed");
            }
        }
        require(found_string, "lexer did not produce a string token");
        const auto strings = analyze_source(string_source);
        const auto string_id = std::get<AstExprStmt>(strings.ast.stmt(strings.ast.functions()[0].body[0]).kind).value;
        const auto& string_call = std::get<AstCallExpr>(strings.ast.expr(string_id).kind);
        const auto argument = string_call.arguments[0];
        std::string expected_string = "don't \"quote\" # \\ A";
        expected_string.push_back('\0');
        expected_string += 'B';
        require(std::get<AstStringExpr>(strings.ast.expr(argument).kind).value == expected_string,
                "string parser changed content or truncated at NUL");
        require(strings.semantics.expressions.at(argument).type == strings.semantics.types.string_literal(),
                "string argument type was not registered");
        const auto escapes = analyze_source(
            "def f() -> i32:\n    print(\"a\\nb\\rc\\td\")\n    return 0\n");
        const auto escapes_id = std::get<AstExprStmt>(escapes.ast.stmt(escapes.ast.functions()[0].body[0]).kind).value;
        const auto escapes_arg = std::get<AstCallExpr>(escapes.ast.expr(escapes_id).kind).arguments[0];
        require(std::get<AstStringExpr>(escapes.ast.expr(escapes_arg).kind).value == "a\nb\rc\td",
                "newline, carriage return or tab escape changed");
        reject("def f() -> i32:\n    print(\"trailing\\", DiagnosticKind::Lex,
               "unterminated string literal");
        reject("def f() -> i32:\n    print(\"unterminated)\n    return 0\n", DiagnosticKind::Lex,
               "unterminated string literal");
        reject("def f() -> i32:\n    print(\"unterminated", DiagnosticKind::Lex,
               "unterminated string literal");
        reject("def f() -> i32:\n    print(\"bad\\q\")\n    return 0\n", DiagnosticKind::Parse,
               "unsupported string escape");
        reject("def f() -> i32:\n    x: i32 = \"hello\"\n    return x\n", DiagnosticKind::Semantic,
               "got <string literal>");
        const auto concatenated = analyze_source("def f() -> i32:\n    print(\"a\" + \"b\")\n    return 0\n");
        const auto concat_print = std::get<AstExprStmt>(concatenated.ast.stmt(concatenated.ast.functions()[0].body[0]).kind).value;
        const auto concat_argument = std::get<AstCallExpr>(concatenated.ast.expr(concat_print).kind).arguments[0];
        require(concatenated.semantics.expressions.at(concat_argument).type == concatenated.semantics.types.string()
                && concatenated.semantics.expressions.at(concat_argument).builtin == BuiltinId::StringConcat,
                "string concatenation was not resolved");
        reject("def f() -> i32:\n    return \"hello\"\n", DiagnosticKind::Semantic,
               "expected i32");
        const auto shadowed = analyze_source(
            "def calc() -> i32:\n    print(42)\n    return 0\n"
            "def print(x: i32) -> i32:\n    return x\n");
        const auto shadow_id = std::get<AstExprStmt>(shadowed.ast.stmt(shadowed.ast.functions()[0].body[0]).kind).value;
        const auto shadow_callee = std::get<AstCallExpr>(shadowed.ast.expr(shadow_id).kind).callee;
        require(shadowed.semantics.expressions.at(shadow_callee).function == AstFunctionId{1}
                    && !shadowed.semantics.expressions.at(shadow_callee).builtin,
                "builtin incorrectly overrode user function");
        reject("def f() -> i32:\n    print()\n    return 0\n", DiagnosticKind::Semantic,
               "exactly one argument");
        reject("def f() -> i32:\n    Print(1, 2)\n    return 0\n", DiagnosticKind::Semantic,
               "exactly one argument");
        reject("def f() -> i32:\n    x: i32 = print(1)\n    return x\n", DiagnosticKind::Semantic,
               "got None");
        reject("def f(print: i32) -> i32:\n    print(1)\n    return 0\n", DiagnosticKind::Semantic,
               "expected direct function call");
        reject("def f() -> i32:\n    print(1)\n    return 0\n"
               "def __taipan_print() -> i32:\n    return 0\n", DiagnosticKind::Semantic,
               "runtime symbol conflicts");

        const std::string branching_source =
            "def choose(flag: bool, x: i32) -> i32:\n"
            "    if flag:\n"
            "        value: i32 = x + 1\n"
            "        if value > 0:\n"
            "            return value\n"
            "        else:\n"
            "            return 0\n"
            "    else:\n"
            "        value: i32 = x - 1\n"
            "        return value\n";
        const auto branching = analyze_source(branching_source);
        const auto& branch_node = branching.ast.stmt(branching.ast.functions()[0].body[0]);
        const auto& branch = std::get<AstIfStmt>(branch_node.kind);
        require(branch.yes.size() == 2 && branch.no.size() == 2,
                "branch body or nesting lost");
        require(branching.semantics.expressions.at(branch.condition).type == branching.semantics.types.boolean(),
                "branch condition is not bool");
        require(branching.semantics.variables.at(branch.yes[0]).symbol
                    != branching.semantics.variables.at(branch.no[0]).symbol,
                "sibling branch declarations share a symbol");
        require(branching_source.substr(branch_node.span.start, 2) == "if"
                    && branch_node.span.end <= branching_source.size(),
                "branch source span changed");
        (void)analyze_source("def f(flag: bool, x: i32) -> i32:\n"
            "    if flag:\n        print(x)\n    return x\n");
        (void)analyze_source("def f(flag: bool) -> i32:\n"
            "    if flag:\n        x: i32 = 1\n        print(x)\n"
            "    x: i32 = 2\n    return x\n");
        reject("def f(x: i32) -> i32:\n    if x:\n        return x\n    return 0\n",
               DiagnosticKind::Semantic, "expected bool");
        reject("def f() -> i32:\n    if print(1):\n        return 1\n    return 0\n",
               DiagnosticKind::Semantic, "got None");
        reject("def f(flag: bool) -> i32:\n    if flag:\n        return 1\n",
               DiagnosticKind::Semantic, "every path");
        reject("def f(flag: bool) -> i32:\n    if flag:\n        x: i32 = 1\n    return x\n",
               DiagnosticKind::Semantic, "unknown local");
        reject("def f(flag: bool) -> i32:\n    if flag:\n        x: i32 = 1\n"
               "    else:\n        return x\n    return 0\n",
               DiagnosticKind::Semantic, "unknown local");
        reject("def f(flag: bool) -> i32:\n    if flag:\n        return 1\n"
               "    else:\n        return 2\n    print(3)\n",
               DiagnosticKind::Semantic, "unreachable");
        reject("def f() -> i32:\n    else:\n        return 1\n",
               DiagnosticKind::Parse, "expected statement");
        reject("def f() -> i32:\n    if True\n        return 1\n    return 0\n",
               DiagnosticKind::Parse, "expected `:`");
        reject("def f() -> i32:\n    if True:\n    return 1\n",
               DiagnosticKind::Parse, "indented block");

        for (const auto& valid : {
            "def main() -> None:\n    print(1)\n",
            "def main() -> None:\n    return\n",
            "def f() -> None:\n    print(1)\n",
            "def f() -> None:\n    return\n",
            "def f(flag: bool) -> None:\n    if flag:\n        return\n    print(1)\n",
            "def f(flag: bool) -> None:\n    if flag:\n        return\n    else:\n        return\n",
            "def f() -> None:\n    g()\ndef g() -> None:\n    return",
            "@no_alloc\n@inline\ndef f() -> i32:\n    return 42\n",
            "def f() -> i64:\n    return -9223372036854775808\n",
            "def f() -> u32:\n    return 4294967295\n",
            "def f() -> bool:\n    return True == False\n",
            "def f(x: i32) -> i32:\n    return f(x)\n",
            "def f() -> i32:\r\n    return 42\r\n"})
            (void)analyze_source(valid);

        const std::string logical_source =
            "def choose(a: bool, b: bool, c: bool, x: i32) -> bool:\n"
            "    if a:\n        return a\n"
            "    elif b:\n        return b\n"
            "    elif c:\n        return c\n"
            "    else:\n        return not x < 1 or b and not not c\n";
        const auto logical = analyze_source(logical_source);
        const auto& first_branch = std::get<AstIfStmt>(
            logical.ast.stmt(logical.ast.functions()[0].body[0]).kind);
        const auto& second_node = logical.ast.stmt(first_branch.no.at(0));
        const auto& second_branch = std::get<AstIfStmt>(second_node.kind);
        const auto& third_branch = std::get<AstIfStmt>(
            logical.ast.stmt(second_branch.no.at(0)).kind);
        require(logical_source.substr(second_node.span.start, 4) == "elif",
                "elif source span lost");
        const auto logic_id = *std::get<AstReturnStmt>(
            logical.ast.stmt(third_branch.no.at(0)).kind).value;
        const auto& disjunction = std::get<AstBinaryExpr>(logical.ast.expr(logic_id).kind);
        require(disjunction.op == BinaryOp::Or, "or precedence changed");
        const auto& negation = std::get<AstNotExpr>(logical.ast.expr(disjunction.lhs).kind);
        require(std::get<AstBinaryExpr>(logical.ast.expr(negation.operand).kind).op == BinaryOp::Less,
                "not must bind less tightly than comparisons");
        const auto& conjunction = std::get<AstBinaryExpr>(logical.ast.expr(disjunction.rhs).kind);
        require(conjunction.op == BinaryOp::And
                    && logical.semantics.expressions.at(logic_id).type == logical.semantics.types.boolean(),
                "and precedence or logical result type lost");
        const auto& outer_not = std::get<AstNotExpr>(logical.ast.expr(conjunction.rhs).kind);
        require(std::holds_alternative<AstNotExpr>(logical.ast.expr(outer_not.operand).kind),
                "repeated not lost");
        (void)analyze_source("def f() -> None:\n    print(not False or True and False)\n");
        (void)analyze_source("def f(candy: bool, origin: bool, nothing: bool) -> bool:\n"
                            "    return candy or origin and nothing\n");
        reject("def f() -> None:\n    print(not 1)\n", DiagnosticKind::Semantic,
               "integer literal requires an integer type context");
        reject("def f(x: i32) -> bool:\n    return x and True\n", DiagnosticKind::Semantic,
               "expected bool, got i32");
        reject("def f(x: i32) -> bool:\n    return False or x\n", DiagnosticKind::Semantic,
               "expected bool, got i32");
        reject("def f() -> bool:\n    return False and missing\n", DiagnosticKind::Semantic,
               "unknown local");
        reject("def f() -> bool:\n    return True or print(1)\n", DiagnosticKind::Semantic,
               "expected bool, got None");
        reject("def f() -> i32:\n    return True and False\n", DiagnosticKind::Semantic,
               "expected i32, got bool");
        reject("def f() -> None:\n    elif True:\n        return\n", DiagnosticKind::Parse,
               "expected statement");
        reject("def f() -> None:\n    if True:\n        return\n"
               "    else:\n        return\n    elif False:\n        return\n",
               DiagnosticKind::Parse, "expected statement");
        reject("def f() -> None:\n    if True:\n        return\n    elif:\n        return\n",
               DiagnosticKind::Parse, "expected expression");
        reject("def f() -> None:\n    if True:\n        return\n    elif False\n        return\n",
               DiagnosticKind::Parse, "expected `:`");
        reject("def f() -> bool:\n    return True and\n", DiagnosticKind::Parse,
               "expected expression");
        reject("def f() -> bool:\n    return not\n", DiagnosticKind::Parse,
               "expected expression");
        reject("def f(a: bool, b: bool) -> i32:\n    if a:\n        return 1\n"
               "    elif b:\n        return 2\n", DiagnosticKind::Semantic, "every path");
        reject("def f(a: bool) -> i32:\n    if a:\n        x: i32 = 1\n"
               "    elif not a:\n        return x\n    return 0\n",
               DiagnosticKind::Semantic, "unknown local");
        reject("def f(a: bool) -> i32:\n    if a:\n        return 1\n"
               "    elif not a:\n        return 2\n    else:\n        return 3\n    print(4)\n",
               DiagnosticKind::Semantic, "unreachable");

        const std::string loop_source =
            "def count(limit: i32) -> i32:\n"
            "    i: i32 = 0\n"
            "    while i < limit and not i == 3:\n"
            "        saved: i32 = i\n"
            "        i = saved + 1\n"
            "    return i\n";
        const auto loop = analyze_source(loop_source);
        const auto& loop_node = loop.ast.stmt(loop.ast.functions()[0].body[1]);
        const auto& loop_stmt = std::get<AstWhileStmt>(loop_node.kind);
        require(loop_stmt.body.size() == 2
                    && loop_source.substr(loop_node.span.start, 5) == "while"
                    && loop_node.span.end <= loop_source.size()
                    && loop.semantics.expressions.at(loop_stmt.condition).type == loop.semantics.types.boolean(),
                "while body, type or source span lost");
        require(loop.semantics.assignments.at(loop_stmt.body[1]).symbol
                    == loop.semantics.variables.at(loop.ast.functions()[0].body[0]).symbol,
                "loop assignment lost outer binding");
        (void)analyze_source("def f() -> None:\n    while False:\n        print(1)\n");
        (void)analyze_source("def f(flag: bool) -> i32:\n    while flag:\n        return 1\n    return 2\n");
        (void)analyze_source("def f() -> None:\n    while False:\n        x: i32 = 1\n"
                            "    x: i32 = 2\n    print(x)\n");
        reject("def f(x: i32) -> None:\n    while x:\n        return\n",
               DiagnosticKind::Semantic, "expected bool");
        reject("def f() -> None:\n    while print(1):\n        return\n",
               DiagnosticKind::Semantic, "got None");
        reject("def f() -> None:\n    while True\n        return\n",
               DiagnosticKind::Parse, "expected `:`");
        reject("def f() -> None:\n    while:\n        return\n",
               DiagnosticKind::Parse, "expected expression");
        reject("def f() -> None:\n    while True:\n    return\n",
               DiagnosticKind::Parse, "indented block");
        reject("def f() -> None:\n    while False:\n        x: i32 = 1\n    print(x)\n",
               DiagnosticKind::Semantic, "unknown local");
        reject("def f() -> None:\n    while x:\n        x: bool = True\n",
               DiagnosticKind::Semantic, "unknown local");
        reject("def f(flag: bool) -> i32:\n    while flag:\n        return 1\n",
               DiagnosticKind::Semantic, "every path");
        reject("def f() -> i32:\n    while True:\n        return 1\n",
               DiagnosticKind::Semantic, "every path");
        reject("def f() -> None:\n    while True:\n        return\n        print(1)\n",
               DiagnosticKind::Semantic, "unreachable");
        (void)analyze_source("def f() -> None:\n    while False:\n        return\n    else:\n        return\n");
        const auto ranged = analyze_source("def f(n: i32) -> None:\n    for i in range(n):\n        continue\n    else:\n        return\n");
        require(ranged.semantics.ranges.size() == 1, "frontend lost range annotation");
        reject("def f() -> None:\n    break\n", DiagnosticKind::Semantic, "enclosing loop");
        reject("def f() -> None:\n    for i in range(1, 2, 0):\n        continue\n",
               DiagnosticKind::Semantic, "step must not be zero");

        const std::string reassignment_source =
            "def update(x: i32) -> i32:\n    y: i32 = x\n    x = x + 1\n    y = 2\n    return y\n";
        const auto reassignment = analyze_source(reassignment_source);
        const auto& update = reassignment.ast.functions()[0];
        const auto& assign = std::get<AstAssignStmt>(reassignment.ast.stmt(update.body[1]).kind);
        require(assign.name == "x"
                    && reassignment.semantics.assignments.at(update.body[1]).symbol
                        == reassignment.semantics.functions[0].parameters[0].symbol
                    && reassignment.semantics.assignments.at(update.body[2]).symbol
                        == reassignment.semantics.variables.at(update.body[0]).symbol,
                "assignment target did not resolve to the existing binding");
        require(reassignment.semantics.expressions.at(assign.value).type == reassignment.semantics.types.i32()
                    && reassignment.semantics.assignments.size() == 2
                    && reassignment.semantics.variables.size() == 1,
                "assignment context was lost or assignment created a declaration");
        const auto assign_span = reassignment.ast.stmt(update.body[1]).span;
        require(reassignment_source.substr(assign_span.start, assign_span.end - assign_span.start)
                    == "x = x + 1\n", "assignment source span changed");
        reject("def f() -> None:\n    x = 1\n", DiagnosticKind::Semantic, "unknown assignment target");
        reject("def f() -> None:\n    x: i32 = 1\n    x = True\n",
               DiagnosticKind::Semantic, "expected i32");
        reject("def f() -> None:\n    x: i32 = 1\n    x = 2147483648\n",
               DiagnosticKind::Semantic, "out of range");
        reject("def f() -> None:\n    x: i32 = 1\n    x =\n", DiagnosticKind::Parse, "expected expression");

        const auto no_value = analyze_source("def f() -> None:\n    return\n");
        require(no_value.semantics.functions[0].return_type == no_value.semantics.types.void_type()
                    && !std::get<AstReturnStmt>(no_value.ast.stmt(no_value.ast.functions()[0].body[0]).kind).value,
                "None return lost its type or acquired a value");
        reject("def f() -> None:\n    return 1\n", DiagnosticKind::Semantic,
               "None function cannot return a value");
        reject("def main(x: i32) -> None:\n    return\n", DiagnosticKind::Semantic,
               "main returning None must not take parameters");
        for (const auto* invalid_main : {
            "def main() -> i32:\n    return 1\n",
            "def main() -> i64:\n    return 1\n",
            "def main() -> u32:\n    return 1\n",
            "def main() -> bool:\n    return True\n"})
            reject(invalid_main, DiagnosticKind::Semantic,
                   "main must explicitly return None");
        reject("def main():\n    return\n", DiagnosticKind::Parse, "expected `->`");
        reject("def f() -> None:\n    return print(1)\n", DiagnosticKind::Semantic,
               "None function cannot return a value");
        reject("def f() -> i32:\n    return\n", DiagnosticKind::Semantic,
               "return requires a value");
        reject("def f(x: None) -> None:\n    return\n", DiagnosticKind::Semantic,
               "None is only allowed as a return type");
        reject("def f() -> None:\n    x: None = print(1)\n", DiagnosticKind::Semantic,
               "None is only allowed as a return type");
        reject("def f() -> i32:\n    x: i32 = g()\n    return x\n"
               "def g() -> None:\n    return\n", DiagnosticKind::Semantic, "got None");
        reject("def f() -> None:\n    return\n    print(1)\n", DiagnosticKind::Semantic,
               "unreachable");
        reject("def f() -> None:\n    if True:\n        return\n"
               "    else:\n        return\n    print(1)\n", DiagnosticKind::Semantic,
               "unreachable");

        reject("def f() -> i32:\n    return $\n", DiagnosticKind::Lex, "unsupported character");
        reject("def f() -> i32\n    return 1\n", DiagnosticKind::Parse, "expected");
        reject("def f() -> i32:\n    return missing\n", DiagnosticKind::Semantic, "unknown local");
        reject("def f() -> i32:\n    return 2147483648\n", DiagnosticKind::Semantic, "out of range");
        reject("def f() -> i32:\n    return True\n", DiagnosticKind::Semantic, "expected i32");
        reject("@extern\ndef f() -> i32\n", DiagnosticKind::Semantic,
               "extern requires exactly one C ABI");
        std::cout << "frontend AST/semantic annotation and diagnostic checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
