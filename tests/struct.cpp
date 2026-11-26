#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reject_tir(const taipan::Tir& tir, const char* message) {
    try { (void)taipan::analyze_memory(tir); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("invalid aggregate TIR accepted");
}
}

int main() {
    try {
        using namespace taipan;
        const auto frontend = analyze_source(
            "proto Sum:\n    def sum(self) -> i32\n@follows(Sum)\nstruct Point:\n"
            "    x: i32\n    y: i32\n    def sum(self) -> i32:\n        return self.x + self.y\n"
            "@no_alloc\ndef choose(flag: bool) -> i32:\n    p: Point = Point(1, 2)\n"
            "    saved: Point = p\n    if flag:\n        p = Point(3, 4)\n"
            "    return p.sum() + saved.x\n");
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto analysis = analyze_memory(tir);
        const auto plan = plan_memory(tir, analysis);
        const auto llvm = emit_llvm(tir, plan);
        require(llvm.find("%taipan.Point = type { i32, i32 }") != std::string::npos
                && llvm.find("phi %taipan.Point") != std::string::npos
                && llvm.find("extractvalue") != std::string::npos
                && llvm.find("@Point.sum") != std::string::npos, "aggregate lowering incomplete");
        require(llvm.find("alloca") == std::string::npos && llvm.find("store ") == std::string::npos
                && llvm.find("load ") == std::string::npos && llvm.find("memcpy") == std::string::npos
                && llvm.find("malloc") == std::string::npos, "aggregate snapshot introduced storage or heap copying");
        const auto& facts = analysis.functions[1];
        require(!facts.effects.may_allocate && facts.places[1].mutability == BindingMutability::Mutable
                && facts.places[2].mutability == BindingMutability::Immutable,
                "aggregate rebinding or allocation inference incorrect");
        auto invalid = tir;
        bool changed = false;
        for (auto& value : invalid.functions[1].values) {
            if (auto* construct = std::get_if<TirConstruct>(&value.kind)) {
                construct->fields[1] = construct->fields[0]; changed = true; break;
            }
        }
        require(changed, "missing constructor fixture");
        reject_tir(invalid, "invalid TIR struct field initializer");
        invalid = tir;
        for (auto& value : invalid.functions[0].values)
            if (auto* field = std::get_if<TirField>(&value.kind)) { field->index = 99; break; }
        reject_tir(invalid, "invalid TIR field extraction");
        invalid = tir;
        invalid.types.set_fields(frontend.semantics.structures[0].type, {frontend.semantics.structures[0].type});
        reject_tir(invalid, "non-Copy place");
        const auto effect = analyze_source(
            "struct Logger:\n    value: i32\n    def show(self) -> None:\n        print(self.value)\n"
            "@no_alloc\ndef f(log: Logger) -> None:\n    log.show()\n");
        const auto effect_tir = lower_tir(effect.ast, effect.semantics);
        const auto effect_analysis = analyze_memory(effect_tir);
        require(effect_analysis.functions[1].effects.may_allocate, "method call effect lost");
        try {
            (void)plan_memory(effect_tir, effect_analysis);
            throw std::runtime_error("method call bypassed no_alloc");
        } catch (const DiagnosticError& error) {
            require(std::string(error.what()).find("@no_alloc") != std::string::npos, error.what());
        }
        const auto mutation = analyze_source(
            "proto Advance:\n    def advance(self) -> None\n@follows(Advance)\nstruct Counter:\n    value: i32\n"
            "    def advance(self) -> None:\n        self.add(1)\n"
            "    def add(self, n: i32) -> i32:\n        self.value = self.value + n\n        return self.value\n"
            "@no_alloc\ndef f(flag: bool) -> i32:\n    c: Counter = Counter(1)\n"
            "    saved: Counter = c\n    if flag:\n        c.advance()\n"
            "    while c.value < 4:\n        c.value = c.value + 1\n"
            "    return c.value + saved.value\n");
        const auto mutation_tir = lower_tir(mutation.ast, mutation.semantics);
        const auto mutation_analysis = analyze_memory(mutation_tir);
        const auto mutation_llvm = emit_llvm(mutation_tir, plan_memory(mutation_tir, mutation_analysis));
        require(mutation_tir.functions[0].mutates_receiver && mutation_tir.functions[1].mutates_receiver
                && !mutation_tir.functions[2].mutates_receiver
                && mutation.semantics.functions[0].parameters[0].access == AccessMode::InOut,
                "inferred receiver effect lost between frontend and TIR");
        require(mutation_analysis.functions[2].places[1].mutability == BindingMutability::Mutable
                && mutation_analysis.functions[2].places[2].mutability == BindingMutability::Immutable
                && !mutation_analysis.functions[2].effects.may_allocate,
                "field update lost snapshot or added allocation effect");
        require(mutation_llvm.find("insertvalue") != std::string::npos
                && mutation_llvm.find("phi %taipan.Counter") != std::string::npos
                && mutation_llvm.find("alloca") == std::string::npos
                && mutation_llvm.find("memcpy") == std::string::npos
                && mutation_llvm.find("malloc") == std::string::npos,
                "receiver update did not retain aggregate register lowering");
        invalid = mutation_tir;
        for (auto& value : invalid.functions[1].values)
            if (auto* update = std::get_if<TirUpdateField>(&value.kind)) { update->index = 99; break; }
        reject_tir(invalid, "invalid TIR field update");
        invalid = mutation_tir;
        std::get<TirReturn>(invalid.functions[1].blocks[0].terminator).receiver.reset();
        reject_tir(invalid, "invalid TIR receiver return");
        invalid = mutation_tir;
        for (auto& value : invalid.functions[0].values)
            if (auto* receiver = std::get_if<TirReceiver>(&value.kind)) { receiver->call = ValueId{0}; break; }
        reject_tir(invalid, "invalid TIR receiver result");
        std::cout << "struct TIR, snapshots, receiver mutation, effects and LLVM checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
