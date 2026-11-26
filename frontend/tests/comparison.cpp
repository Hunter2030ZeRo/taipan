#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject(const std::string& source, const char* expected) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(expected) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid comparison accepted");
}
}

int main() {
    try {
        using namespace taipan;
        const std::string operators = "!= <= >= == < >\n";
        const auto tokens = Lexer(operators).lex();
        const std::vector<TokenKind> kinds{TokenKind::NotEqual, TokenKind::LessEqual,
            TokenKind::GreaterEqual, TokenKind::EqualEqual, TokenKind::Less, TokenKind::Greater};
        for (std::size_t i = 0; i < kinds.size(); ++i) {
            require(tokens[i].kind == kinds[i], "comparison token split");
            require(operators.substr(tokens[i].span.start, tokens[i].span.end - tokens[i].span.start)
                == tokens[i].text, "comparison token span lost");
        }
        for (const auto* type : {"i32", "i64", "u32", "f32", "f64", "str"})
            for (const auto* op : {"!=", "<=", ">="}) {
                const auto result = analyze_source(std::string("def f(a: ") + type + ", b: " + type
                    + ") -> bool:\n    value: auto = a " + op + " b\n    return value\n");
                require(result.semantics.variables.begin()->second.type == result.semantics.types.boolean(),
                    "comparison auto result is not bool");
            }
        (void)analyze_source("def f(a: bool, b: bool) -> bool:\n    return a != b\n");
        const auto parsed = analyze_source("def f(a: i64, b: i64) -> bool:\n    return not a + 1 <= b * 2 and a != b\n");
        const auto& returned = std::get<AstReturnStmt>(parsed.ast.stmt(parsed.ast.functions().front().body.front()).kind);
        const auto& conjunction = std::get<AstBinaryExpr>(parsed.ast.expr(*returned.value).kind);
        require(conjunction.op == BinaryOp::And, "logical precedence changed");
        const auto& negated = std::get<AstNotExpr>(parsed.ast.expr(conjunction.lhs).kind);
        const auto& compared = std::get<AstBinaryExpr>(parsed.ast.expr(negated.operand).kind);
        require(compared.op == BinaryOp::LessEqual, "comparison precedence changed");
        require(std::get<AstBinaryExpr>(parsed.ast.expr(compared.lhs).kind).op == BinaryOp::Add
            && std::get<AstBinaryExpr>(parsed.ast.expr(compared.rhs).kind).op == BinaryOp::Multiply,
            "arithmetic precedence changed");
        const auto formatted = format_source("def f(a:i64,b:i64)->bool:\n  return a!=-1 and a<=b or a>=b\n");
        require(formatted.find("a != -1 and a <= b or a >= b") != std::string::npos,
            "comparison formatting split tokens or unary minus");
        require(format_source(formatted) == formatted, "comparison formatter is not idempotent");
        for (const auto* op : {"<=", ">="})
            reject(std::string("def f() -> bool:\n    return True ") + op + " False\n", "invalid binary operand");
        for (const auto* op : {"!=", "<=", ">="}) {
            reject(std::string("def f(a: i32, b: i64) -> bool:\n    return a ") + op + " b\n", "expected i32");
            reject(std::string("def f() -> bool:\n    return 1 ") + op + " 2 < 3\n", "chained comparisons");
            reject(std::string("def f() -> bool:\n    return 1 < 2 ") + op + " 3\n", "chained comparisons");
            reject(std::string("def f() -> bool:\n    return 1 ") + op + "\n", "expected expression");
        }
        reject("def f() -> bool:\n    return !True\n", "logical negation uses 'not'");
        reject("def f() -> bool:\n    return 1 ! = 2\n", "expected '=' after '!'");
        reject("def f() -> bool:\n    return 1 < = 2\n", "expected expression");
        reject("def f() -> bool:\n    return Buffer(1) != Buffer(1)\n", "invalid binary operand");
        require(lint_source("def f(a: i64, b: i64) -> bool:\n    return a <= b\n").empty(), "comparison lint lost reads");
        std::cout << "comparison frontend checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
