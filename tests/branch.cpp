#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "ir/tir.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"
#include "driver/driver.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

taipan::Tir phi_fixture() {
    using namespace taipan;
    Tir tir;
    TirFunction function;
    function.id = AstFunctionId{0};
    function.name = "choose_phi";
    function.parameters = {tir.types.boolean()};
    function.return_type = tir.types.i32();
    function.entry = BlockId{0};
    function.places = {{SymbolId{0}, tir.types.boolean(), 0, {}},
                       {SymbolId{1}, tir.types.i32(), {}, {}}};
    function.values = {{TirRead{PlaceId{0}}, tir.types.boolean(), {}},
                       {TirInteger{41}, tir.types.i32(), {}},
                       {TirInteger{42}, tir.types.i32(), {}},
                       {TirRead{PlaceId{1}}, tir.types.i32(), {}}};
    // The merge precedes its predecessors in storage to exercise CFG ordering.
    function.blocks = {
        {BlockId{0}, {ValueId{0}}, TirBranch{ValueId{0}, BlockId{2}, BlockId{3}}},
        {BlockId{1}, {ValueId{3}}, TirReturn{ValueId{3}}},
        {BlockId{2}, {ValueId{1}, TirAssign{PlaceId{1}, ValueId{1}}}, TirJump{BlockId{1}}},
        {BlockId{3}, {ValueId{2}, TirAssign{PlaceId{1}, ValueId{2}}}, TirJump{BlockId{1}}}
    };
    tir.functions.push_back(std::move(function));
    return tir;
}

void reject_tir(const taipan::Tir& tir, taipan::DiagnosticKind kind, const char* message) {
    try {
        (void)taipan::analyze_memory(tir);
    } catch (const taipan::DiagnosticError& error) {
        require(error.kind == kind, "wrong TIR diagnostic phase");
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("invalid branch TIR accepted");
}

}

int main(int argc, char** argv) {
    try {
        using namespace taipan;
        const auto phi = phi_fixture();
        const auto phi_analysis = analyze_memory(phi);
        const auto phi_plan = plan_memory(phi, phi_analysis);
        const auto phi_llvm = emit_llvm(phi, phi_plan);
        if (argc == 3 && std::string(argv[1]) == "--emit-phi") {
            std::ofstream output(argv[2]);
            output << phi_llvm;
            require(static_cast<bool>(output), "cannot write PHI fixture");
            return 0;
        }
        require(argc == 1, "invalid branch test arguments");
        const auto& facts = phi_analysis.functions[0];
        require(facts.blocks[1].initialized_in[1], "merge lost definite initialization");
        require(facts.blocks[1].live_in[1] && facts.blocks[2].live_out[1]
                    && !facts.blocks[2].live_in[1], "branch liveness is incorrect");
        require(facts.blocks[0].live_in[0] && !facts.blocks[0].live_in[1],
                "entry liveness is incorrect");
        require(phi_llvm.find("phi i32") != std::string::npos
                    && phi_llvm.find("alloca") == std::string::npos,
                "register merge did not use an LLVM PHI");
        require(analyze_control_flow(phi.functions[0]).order
                    == std::vector<BlockId>{BlockId{0}, BlockId{2}, BlockId{3}, BlockId{1}},
                "CFG traversal used storage order");

        auto invalid = phi;
        invalid.functions[0].blocks[2].instructions.pop_back();
        reject_tir(invalid, DiagnosticKind::Semantic, "uninitialized place");
        invalid = phi;
        invalid.functions[0].blocks[1].terminator = TirReturn{ValueId{1}};
        reject_tir(invalid, DiagnosticKind::Internal, "does not dominate use");
        invalid = phi;
        invalid.functions[0].blocks[2].terminator = TirJump{BlockId{99}};
        reject_tir(invalid, DiagnosticKind::Internal, "invalid TIR branch target");
        invalid = phi;
        invalid.functions[0].blocks[2].terminator = TirJump{BlockId{0}};
        reject_tir(invalid, DiagnosticKind::Internal, "TIR entry has predecessors");
        invalid = phi;
        invalid.functions[0].values[0] = {TirInteger{1}, invalid.types.i32(), {}};
        reject_tir(invalid, DiagnosticKind::Internal, "invalid TIR branch condition");
        invalid = phi;
        invalid.functions[0].blocks[3].instructions = {ValueId{1}, TirAssign{PlaceId{1}, ValueId{1}}};
        reject_tir(invalid, DiagnosticKind::Internal, "duplicate TIR value definition");

        const auto frontend = analyze_source(
            "def choose(flag: bool, x: i32) -> i32:\n"
            "    if flag:\n        return x\n    else:\n        return 0\n");
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        require(tir.functions[0].blocks.size() == 3, "returning branches created an extra merge");
        require(std::holds_alternative<TirBranch>(tir.functions[0].blocks[0].terminator),
                "source branch did not lower to a TIR branch");
        const auto llvm = emit_llvm(tir, plan_memory(tir, analyze_memory(tir)));
        require(llvm.find("br i1") != std::string::npos, "LLVM conditional branch missing");

        const auto early = analyze_source(
            "def f(flag: bool) -> i32:\n    if flag:\n        return 1\n    return 2\n");
        const auto early_tir = lower_tir(early.ast, early.semantics);
        (void)emit_llvm(early_tir, plan_memory(early_tir, analyze_memory(early_tir)));

        const auto effect = analyze_source(
            "def caller(flag: bool) -> i32:\n"
            "    if flag:\n        return log()\n    return 0\n"
            "def log() -> i32:\n    print(1)\n    return 1\n");
        const auto effect_tir = lower_tir(effect.ast, effect.semantics);
        const auto effect_analysis = analyze_memory(effect_tir);
        require(effect_analysis.functions[0].effects.may_allocate,
                "branch call effects did not reach the caller");
        const auto no_alloc = analyze_source(
            "@no_alloc\ndef f(flag: bool) -> i32:\n"
            "    if flag:\n        print(1)\n    return 0\n");
        const auto no_alloc_tir = lower_tir(no_alloc.ast, no_alloc.semantics);
        try {
            (void)plan_memory(no_alloc_tir, analyze_memory(no_alloc_tir));
            throw std::runtime_error("conditional print bypassed no_alloc");
        } catch (const DiagnosticError& error) {
            require(error.kind == DiagnosticKind::Semantic, "wrong no_alloc diagnostic phase");
        }
        std::cout << "branch CFG, memory flow and LLVM merge checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
