#include <iostream>
#include <stdexcept>
#include <string>
#include "driver/driver.hpp"
#include "backend/llvm/llvm.hpp"
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void reject_return(const taipan::Tir& tir) {
    try {
        (void)taipan::analyze_memory(tir);
    } catch (const taipan::DiagnosticError& error) {
        require(error.kind == taipan::DiagnosticKind::Internal, "wrong return diagnostic phase");
        require(std::string(error.what()).find("invalid TIR return type") != std::string::npos,
                error.what());
        return;
    }
    throw std::runtime_error("invalid TIR return accepted");
}

}

int main() {
    try {
        using namespace taipan;
        for (const auto* source : {
            "def f() -> None:\n    return\n",
            "def f() -> None:\n    print(1)\n",
            "def f(flag: bool) -> None:\n    if flag:\n        return\n    print(1)\n",
            "def f(flag: bool) -> None:\n    if flag:\n        return\n    else:\n        return\n",
            "def f(flag: bool) -> None:\n    if flag:\n        print(1)\n    else:\n        print(2)\n",
            "def f(flag: bool) -> None:\n    if flag:\n        if flag:\n            return\n        print(1)\n"}) {
            const auto frontend = analyze_source(source);
            const auto tir = lower_tir(frontend.ast, frontend.semantics);
            const auto llvm = emit_llvm(tir, plan_memory(tir, analyze_memory(tir)));
            require(llvm.find("define void @f(") != std::string::npos
                        && llvm.find("ret void") != std::string::npos,
                    "None function did not emit void returns");
            for (const auto& block : tir.functions[0].blocks) {
                if (const auto* returned = std::get_if<TirReturn>(&block.terminator))
                    require(!returned->value, "None return carries a TIR value");
            }
        }
        const auto frontend = analyze_source(
            "def caller() -> None:\n    callee()\n"
            "def callee() -> None:\n    print(1)\n");
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto analysis = analyze_memory(tir);
        require(analysis.functions[0].effects.may_allocate, "None call lost its effects");
        const auto llvm = emit_llvm(tir, plan_memory(tir, analysis));
        require(llvm.find("call void @callee()") != std::string::npos,
                "None user call did not emit a void call");

        auto invalid = tir;
        invalid.functions[0].blocks[0].terminator = TirReturn{ValueId{0}};
        reject_return(invalid);
        invalid = tir;
        invalid.functions[0].return_type = tir.types.i32();
        reject_return(invalid);
        try {
            (void)compile("@no_alloc\ndef f() -> None:\n    g()\n"
                          "def g() -> None:\n    print(1)\n", OutputKind::Check);
            throw std::runtime_error("None call bypassed no_alloc");
        } catch (const DiagnosticError& error) {
            require(error.kind == DiagnosticKind::Semantic, "wrong no_alloc diagnostic phase");
        }
        std::cout << "None returns, CFG, effects and LLVM checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
