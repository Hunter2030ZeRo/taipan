#include <iostream>
#include <stdexcept>
#include <string>
#include "driver/driver.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/semantic.hpp"
#include "backend/llvm/llvm.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void reject(const std::string& source, const std::string& message) {
    try {
        (void)taipan::compile(source, taipan::OutputKind::Check);
    } catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid program accepted: " + message);
}

}

int main() {
    try {
        using namespace taipan;
        const std::string source =
            "def calc() -> i32:\n    x: i32 = add(20, 22)\n    return x\n\n"
            "def add(a: i32, b: i32) -> i32:\n    return a + b\n";
        const auto ast = Parser(Lexer(source).lex()).parse();
        const auto semantics = Semantic(ast).analyze();
        const auto tir = lower_tir(ast, semantics);
        require(tir.functions[0].blocks.size() == 1, "missing CFG entry");
        require(tir.functions[0].places.size() == 1, "missing local place");
        const auto analysis = analyze_memory(tir);
        require(analysis.functions[0].effects.calls.at(0) == AstFunctionId{1}, "call not resolved by ID");
        require(analysis.functions[0].places[0].last_read.has_value(), "missing last use");
        const auto plan = plan_memory(tir, analysis);
        const auto direct = emit_llvm(tir, plan);
        const auto llvm = compile(source, OutputKind::Llvm);
        require(direct == llvm, "driver did not emit the analyzed TIR directly");
        require(llvm.find("alloca") == std::string::npos, "unexpected stack storage");
        require(llvm.find("call i32 @add") != std::string::npos, "missing direct call");
        auto reject_backend = [&](const Tir& input, const MemoryPlan& memory, const char* message) {
            try {
                (void)emit_llvm(input, memory);
            } catch (const DiagnosticError& error) {
                require(error.kind == DiagnosticKind::Internal, "wrong backend diagnostic phase");
                require(std::string(error.what()).find(message) != std::string::npos, error.what());
                return;
            }
            throw std::runtime_error("invalid TIR or memory plan accepted");
        };
        auto invalid_plan = plan;
        invalid_plan.functions.pop_back();
        reject_backend(tir, invalid_plan, "invalid memory plan");
        invalid_plan = plan;
        invalid_plan.functions[0].places.clear();
        reject_backend(tir, invalid_plan, "invalid memory plan");
        invalid_plan = plan;
        invalid_plan.functions[0].initialized_in.at(tir.functions[0].entry.value).at(0) = true;
        reject_backend(tir, invalid_plan, "memprove rejected the initialization certificate");
        auto invalid_tir = tir;
        invalid_tir.functions[0].blocks.push_back(invalid_tir.functions[0].blocks.front());
        reject_backend(invalid_tir, plan, "invalid TIR block identity");
        invalid_tir = tir;
        invalid_tir.functions[0].blocks[0].terminator = TirJump{BlockId{0}};
        reject_backend(invalid_tir, plan, "TIR entry has predecessors");

        const auto snapshot_ast = Parser(Lexer("def snapshot(x: i32) -> i32:\n    return x + x\n").lex()).parse();
        auto snapshot = lower_tir(snapshot_ast, Semantic(snapshot_ast).analyze());
        auto& function = snapshot.functions[0];
        const ValueId replacement{static_cast<std::uint32_t>(function.values.size())};
        function.values.push_back({TirInteger{7}, snapshot.types.i32(), {}});
        auto& instructions = function.blocks[0].instructions;
        instructions.insert(instructions.begin() + 1, {replacement, TirAssign{PlaceId{0}, replacement}});
        const auto snapshot_plan = plan_memory(snapshot, analyze_memory(snapshot));
        const auto snapshot_llvm = emit_llvm(snapshot, snapshot_plan);
        require(snapshot_llvm.find("@llvm.sadd.with.overflow.i32(i32 %0, i32 7)") != std::string::npos,
                "a later place write changed the value of an earlier read");
        require(snapshot_llvm.find("alloca") == std::string::npos
                    && snapshot_llvm.find("store ") == std::string::npos
                    && snapshot_llvm.find("load ") == std::string::npos,
                "register plan emitted memory accesses");
        auto uninitialized = snapshot;
        uninitialized.functions[0].places[0].parameter.reset();
        try {
            (void)analyze_memory(uninitialized);
            throw std::runtime_error("uninitialized TIR read accepted by memory analysis");
        } catch (const DiagnosticError& error) {
            require(error.kind == DiagnosticKind::Semantic, "wrong initialization diagnostic phase");
        }
        // The independent certificate gate now rejects this forged entry fact
        // before it can reach LLVM's missing-place-definition diagnostic.
        reject_backend(uninitialized, snapshot_plan, "memprove rejected the initialization certificate");
        const auto print_ast = Parser(Lexer(
            "def calc() -> i32:\n    return log(42)\n"
            "def log(x: i32) -> i32:\n    print(x)\n    return x\n").lex()).parse();
        const auto print_tir = lower_tir(print_ast, Semantic(print_ast).analyze());
        const auto print_analysis = analyze_memory(print_tir);
        require(print_analysis.functions[0].effects.may_allocate
                    && print_analysis.functions[1].effects.may_allocate,
                "print runtime effects did not propagate through user calls");
        require(print_analysis.functions[1].effects.calls.empty(),
                "builtin was treated as a user function ID");
        const auto print_plan = plan_memory(print_tir, print_analysis);
        const auto print_llvm = emit_llvm(print_tir, print_plan);
        require(print_llvm.find("call void @__taipan_print(i32 0, i64") != std::string::npos,
                "print runtime call missing");
        const auto string_ast = Parser(Lexer(
            "def calc() -> i32:\n    print(\"A\\0B\")\n    return 0\n").lex()).parse();
        const auto string_tir = lower_tir(string_ast, Semantic(string_ast).analyze());
        const auto& literal = std::get<TirStringLiteral>(string_tir.functions[0].values[0].kind);
        require(literal.value == std::string("A\0B", 3), "TIR lost an embedded NUL");
        const auto string_analysis = analyze_memory(string_tir);
        require(string_tir.functions[0].places.empty() && string_analysis.functions[0].effects.may_allocate,
                "string literal storage or print effects changed");
        const auto string_llvm = emit_llvm(string_tir, plan_memory(string_tir, string_analysis));
        require(string_llvm.find("call void @__taipan_print(i32 4, i64 0, ptr") != std::string::npos
                    && string_llvm.find("__taipan_print_string") == std::string::npos
                    && string_llvm.find("alloca") == std::string::npos,
                "string print did not use the shared runtime and static storage");
        reject("@no_alloc\ndef f() -> i32:\n    print(\"hello\")\n    return 0\n", "may allocate");
        reject("@no_alloc\ndef f() -> i32:\n    print(42)\n    return 0\n", "may allocate");
        reject("@no_alloc\ndef f() -> i32:\n    return log(42)\n"
               "def log(x: i32) -> i32:\n    print(x)\n    return x\n", "may allocate");
        reject("def f() -> i32:\n    return print(42)\n", "got None");
        reject("def f() -> i32:\n    print(print(42))\n    return 0\n", "integer or bool");
        reject("def f() -> i32:\n    print(missing)\n    return 0\n", "unknown local");
        for (const auto& valid : {
            "def f() -> i64:\n    return 9223372036854775807",
            "def f() -> i64:\n    return -9223372036854775808\n",
            "def f() -> i32:\n    return -2147483648\n",
            "@no_alloc\n@inline\ndef f() -> i32:\n    return 42\n",
            "def f() -> u32:\n    return 4294967295\n",
            "def f(a: u32) -> bool:\n    return a > 2147483648\n",
            "def f() -> bool:\n    return True == False\n",
            "def f() -> i32:\n\t# comment\n\treturn (2 + 3) * 4\n",
            "def f() -> i32:\r\n    return 42\r\n",
            "def f(x: i32) -> i32:\n    return f(x)\n"}) {
            (void)compile(valid, OutputKind::Check);
        }
        reject("def f() -> i32:\n    return missing\n", "unknown local");
        reject("def f() -> i32:\n    return missing(1)\n", "unknown function");
        reject("def f(x: i32) -> i32:\n    return f()\n", "argument count");
        reject("def f(x: i32, x: i32) -> i32:\n    return x\n", "duplicate parameter");
        reject("def f() -> i32:\n    return 1\ndef f() -> i32:\n    return 2\n", "duplicate function");
        reject("def f() -> i32:\n    x: i32 = x\n    return x\n", "unknown local");
        reject("def f() -> i32:\n    x: i32 = 1\n    x: i32 = 2\n    return x\n", "duplicate local");
        reject("def f() -> i32:\n    x: i32 = 1\n", "must return");
        reject("def f() -> i32:\n    return 1\n    return 2\n", "unreachable");
        reject("def f() -> i32:\n    return 2147483648\n", "out of range");
        reject("def f() -> u32:\n    return 4294967296\n", "out of range");
        reject("def f() -> u32:\n    return -1\n", "out of range");
        reject("@inline(1)\ndef f() -> i32:\n    return 1\n", "does not accept arguments");
        reject("@extern\ndef f() -> i32\n", "extern requires exactly one C ABI");
        require(compile("@inline\ndef f() -> i32:\n    return 1\n", OutputKind::Llvm).find("inlinehint") != std::string::npos,
                "inline metadata missing from LLVM");
        reject("def f() -> i64:\n    return 9223372036854775808\n", "64-bit range");
        reject("def f(x: i32, y: i64) -> i64:\n    return x + y\n", "expected i32");
        reject("def f() -> i32:\n    return True\n", "expected i32");
        reject("def f() -> bool:\n    return 1 < 2 < 3\n", "chained comparisons");
        reject("def f() -> i32:\n    return 1 / 0\n", "division or modulo by zero");
        reject("def f() -> i32:\n    return 1\n  return 2\n", "indentation");
        reject("class Foo:\n", "not supported");
        reject("unsafe:\n", "expected `def`");
        (void)compile("@no_alloc\ndef search(s: str) -> i64:\n    return len(s) + s.find(\"a\")\n", OutputKind::Check);
        (void)compile("@no_alloc\ndef literal() -> str:\n    return \"static\"\n", OutputKind::Check);
        (void)compile("@no_alloc\ndef numeric(x: f32) -> f64:\n    return f64(x) / 0.0\n", OutputKind::Check);
        reject("@no_alloc\ndef change(s: str) -> str:\n    return s.upper()\n", "may allocate");
        reject("@no_alloc\ndef caller(s: str) -> str:\n    return change(s)\ndef change(s: str) -> str:\n    return s + \"!\"\n", "may allocate");
        std::cout << "scalar pipeline and diagnostic checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
