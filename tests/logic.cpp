#include <iostream>
#include <stdexcept>
#include <string>
#include <set>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

taipan::Tir compile(const std::string& source) {
    const auto frontend = taipan::analyze_source(source);
    return taipan::lower_tir(frontend.ast, frontend.semantics);
}

}

int main() {
    try {
        using namespace taipan;
        const auto tir = compile(
            "def combine(a: bool, b: bool, c: bool) -> bool:\n"
            "    x: bool = a and b or not c\n"
            "    x = not x and (b or c)\n"
            "    return x\n");
        const auto analysis = analyze_memory(tir);
        const auto plan = plan_memory(tir, analysis);
        const auto llvm = emit_llvm(tir, plan);
        require(llvm.find("phi i1") != std::string::npos
                    && llvm.find("br i1") != std::string::npos
                    && llvm.find("alloca") == std::string::npos,
                "logical joins must use register PHIs");
        std::set<std::uint32_t> symbols;
        for (const auto& place : tir.functions[0].places)
            require(symbols.insert(place.symbol.value).second, "temporary symbol collides with source");
        for (const auto& value : tir.functions[0].values) {
            if (const auto* binary = std::get_if<TirBinary>(&value.kind))
                require(binary->op != BinaryOp::And && binary->op != BinaryOp::Or,
                        "eager logical operation reached TIR");
        }
        const auto& function = tir.functions[0];
        const auto flow = analyze_control_flow(function);
        std::size_t checked_results = 0;
        constexpr std::uint32_t first_temporary_symbol = 4;
        for (const auto& block : function.blocks) {
            for (const auto& instruction : block.instructions) {
                const auto* id = std::get_if<ValueId>(&instruction);
                if (!id) continue;
                const auto* read = std::get_if<TirRead>(&function.values[id->value].kind);
                if (!read || function.places[read->place.value].symbol.value < first_temporary_symbol) continue;
                require(flow.predecessors[block.id.value].size() == 2
                            && analysis.functions[0].blocks[block.id.value].initialized_in[read->place.value],
                        "logical result is not initialized on both paths");
                ++checked_results;
            }
        }
        require(checked_results == 4, "logical result initialization checks are incomplete");
        const auto elif_tir = compile(
            "def choose(a: bool, b: bool, c: bool) -> i32:\n"
            "    if a:\n        return 1\n    elif b:\n        return 2\n"
            "    elif c:\n        return 3\n    else:\n        return 4\n");
        require(elif_tir.functions[0].blocks.size() == 7,
                "returning elif chain has an unexpected merge");
        (void)emit_llvm(elif_tir, plan_memory(elif_tir, analyze_memory(elif_tir)));
        const auto effects = compile(
            "@no_alloc\ndef f(a: bool) -> bool:\n    return a or log()\n"
            "def log() -> bool:\n    print(1)\n    return True\n");
        const auto effect_analysis = analyze_memory(effects);
        require(effect_analysis.functions[0].effects.may_allocate,
                "conditional call effect was lost");
        try {
            (void)plan_memory(effects, effect_analysis);
            throw std::runtime_error("logical expression bypassed no_alloc");
        } catch (const DiagnosticError& error) {
            require(error.kind == DiagnosticKind::Semantic
                        && std::string(error.what()).find("@no_alloc") != std::string::npos,
                    "wrong effect diagnostic");
        }
        const auto comparisons = compile(
            "def signed_le(a: i32, b: i32) -> bool:\n    return a <= b\n"
            "def signed_ge(a: i64, b: i64) -> bool:\n    return a >= b\n"
            "def unsigned_le(a: u32, b: u32) -> bool:\n    return a <= b\n"
            "def unsigned_ge(a: u32, b: u32) -> bool:\n    return a >= b\n"
            "def float_ne(a: f32, b: f32) -> bool:\n    return a != b\n"
            "def float_le(a: f64, b: f64) -> bool:\n    return a <= b\n"
            "def float_ge(a: f64, b: f64) -> bool:\n    return a >= b\n"
            "def bool_ne(a: bool, b: bool) -> bool:\n    return a != b\n"
            "def string_le(a: str, b: str) -> bool:\n    return a <= b\n");
        const auto compared_llvm = emit_llvm(comparisons, plan_memory(comparisons, analyze_memory(comparisons)));
        for (const auto* operation : {"icmp sle i32", "icmp sge i64", "icmp ule i32", "icmp uge i32",
                 "fcmp une float", "fcmp ole double", "fcmp oge double", "icmp ne i1", "@__taipan_str_compare"})
            require(compared_llvm.find(operation) != std::string::npos, "wrong comparison LLVM predicate");
        require(compared_llvm.find("fcmp fast") == std::string::npos, "comparison enabled fast math");
        std::cout << "logical CFG, initialization, effects and LLVM checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
