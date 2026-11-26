#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

taipan::Tir fixture() {
    using namespace taipan;
    Tir tir;
    TirFunction function;
    function.id = AstFunctionId{0};
    function.name = "count";
    function.parameters = {tir.types.i32()};
    function.return_type = tir.types.i32();
    function.entry = BlockId{0};
    function.places = {{SymbolId{0}, tir.types.i32(), 0, {}},
                       {SymbolId{1}, tir.types.i32(), {}, {}}};
    function.values = {{TirInteger{0}, tir.types.i32(), {}},
                       {TirRead{PlaceId{1}}, tir.types.i32(), {}},
                       {TirRead{PlaceId{0}}, tir.types.i32(), {}},
                       {TirBinary{BinaryOp::Less, ValueId{1}, ValueId{2}}, tir.types.boolean(), {}},
                       {TirRead{PlaceId{1}}, tir.types.i32(), {}},
                       {TirInteger{1}, tir.types.i32(), {}},
                       {TirBinary{BinaryOp::Add, ValueId{4}, ValueId{5}}, tir.types.i32(), {}},
                       {TirRead{PlaceId{1}}, tir.types.i32(), {}}};
    function.blocks = {
        {BlockId{0}, {ValueId{0}, TirAssign{PlaceId{1}, ValueId{0}}}, TirJump{BlockId{3}}},
        {BlockId{1}, {ValueId{7}}, TirReturn{ValueId{7}}},
        {BlockId{2}, {ValueId{4}, ValueId{5}, ValueId{6}, TirAssign{PlaceId{1}, ValueId{6}}}, TirJump{BlockId{3}}},
        {BlockId{3}, {ValueId{1}, ValueId{2}, ValueId{3}}, TirBranch{ValueId{3}, BlockId{2}, BlockId{1}}}
    };
    tir.functions.push_back(std::move(function));
    return tir;
}

void reject(const taipan::Tir& tir, const char* message) {
    try {
        (void)taipan::analyze_memory(tir);
    } catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("invalid cyclic TIR accepted");
}

}

int main() {
    try {
        using namespace taipan;
        const auto tir = fixture();
        const auto flow = analyze_control_flow(tir.functions[0]);
        require(flow.order.front() == BlockId{0} && flow.order[1] == BlockId{3}
                    && flow.order.size() == 4, "cyclic CFG ignored execution order");
        const auto analysis = analyze_memory(tir);
        const auto& facts = analysis.functions[0];
        require(facts.blocks[3].initialized_in == std::vector<bool>{true, true},
                "loop header lost definite initialization");
        require(facts.blocks[3].live_in == std::vector<bool>{true, true}
                    && facts.blocks[2].live_out == std::vector<bool>{true, true}
                    && facts.blocks[0].live_in == std::vector<bool>{true, false},
                "loop liveness did not converge");
        require(facts.places[0].mutability == BindingMutability::Immutable
                    && facts.places[1].mutability == BindingMutability::Mutable,
                "loop mutability inference failed");
        const auto plan = plan_memory(tir, analysis);
        require(plan.functions[0].initialized_in[3] == facts.blocks[3].initialized_in,
                "memory plan lost loop entry facts");
        const auto llvm = emit_llvm(tir, plan);
        require(llvm.find("phi i32") != std::string::npos
                    && llvm.find("alloca") == std::string::npos
                    && llvm.find("load ") == std::string::npos
                    && llvm.find("store ") == std::string::npos,
                "loop-carried values did not stay in SSA registers");
        auto invalid = tir;
        invalid.functions[0].blocks[0].instructions.pop_back();
        reject(invalid, "uninitialized place");
        invalid = tir;
        invalid.functions[0].blocks[3].terminator = TirBranch{ValueId{6}, BlockId{2}, BlockId{1}};
        reject(invalid, "does not dominate use");
        invalid = tir;
        invalid.functions[0].blocks[2].instructions = {
            ValueId{6}, ValueId{4}, ValueId{5}, TirAssign{PlaceId{1}, ValueId{6}}};
        reject(invalid, "does not dominate use");
        auto invalid_plan = plan;
        invalid_plan.functions[0].initialized_in.clear();
        try {
            (void)emit_llvm(tir, invalid_plan);
            throw std::runtime_error("missing initialization plan accepted");
        } catch (const DiagnosticError& error) {
            require(std::string(error.what()).find("invalid memory plan") != std::string::npos,
                    "wrong plan diagnostic");
        }
        const auto effect_source = analyze_source(
            "@no_alloc\ndef f(flag: bool) -> None:\n    while flag:\n        log()\n"
            "def log() -> None:\n    print(1)\n");
        const auto effects = lower_tir(effect_source.ast, effect_source.semantics);
        const auto effect_analysis = analyze_memory(effects);
        require(effect_analysis.functions[0].effects.may_allocate,
                "loop call effect was lost");
        try {
            (void)plan_memory(effects, effect_analysis);
            throw std::runtime_error("loop bypassed no_alloc");
        } catch (const DiagnosticError& error) {
            require(std::string(error.what()).find("@no_alloc") != std::string::npos,
                    "wrong effect diagnostic");
        }
        std::cout << "loop CFG, fixed-point flow and LLVM PHI checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
