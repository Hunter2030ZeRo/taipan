#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"
#include "driver/driver.hpp"

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void reject(const std::string& source, const char* message) {
    try {
        (void)taipan::compile(source, taipan::OutputKind::Check);
    } catch (const taipan::DiagnosticError& error) {
        require(error.kind == taipan::DiagnosticKind::Semantic, "wrong binding diagnostic phase");
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.end <= source.size() && error.span.start < error.span.end,
                "binding diagnostic lost its source span");
        return;
    }
    throw std::runtime_error("invalid binding program accepted");
}

}

int main() {
    try {
        using namespace taipan;
        const std::string source =
            "def snapshot(a: i32, next: i32) -> i32:\n"
            "    b: i32 = a\n    c: i32 = b\n    a = next\n    return b + c\n";
        const auto frontend = analyze_source(source);
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto analysis = analyze_memory(tir);
        const auto& places = analysis.functions[0].places;
        require(places.size() == 4 && places[0].mutability == BindingMutability::Mutable
                    && places[1].mutability == BindingMutability::Immutable
                    && places[2].mutability == BindingMutability::Immutable
                    && places[3].mutability == BindingMutability::Immutable,
                "binding mutability inference is incorrect");
        require(places[0].initial_value_group == places[2].initial_value_group
                    && places[2].initial_value_group == places[3].initial_value_group
                    && places[0].initial_value_group != places[1].initial_value_group,
                "transitive initial-value sharing was lost");
        const auto llvm = emit_llvm(tir, plan_memory(tir, analysis));
        require(llvm.find("@llvm.sadd.with.overflow.i32(i32 %0, i32 %0)") != std::string::npos,
                "rebinding changed saved logical values");
        require(llvm.find("alloca") == std::string::npos && llvm.find("load ") == std::string::npos
                    && llvm.find("store ") == std::string::npos && llvm.find("memcpy") == std::string::npos,
                "scalar snapshots introduced memory copies");
        const auto report = compile(source, OutputKind::Memory);
        require(report.find("binding: mutable") != std::string::npos
                    && report.find("binding: immutable") != std::string::npos
                    && report.find("initial-value group: 0") != std::string::npos,
                "memory report omits inferred binding facts");

        const auto branch_source = analyze_source(
            "def choose(flag: bool, a: i32) -> i32:\n    b: i32 = a\n"
            "    if flag:\n        a = a + 1\n    else:\n        a = a + 2\n"
            "    return a + b\n");
        const auto branch_tir = lower_tir(branch_source.ast, branch_source.semantics);
        const auto branch_analysis = analyze_memory(branch_tir);
        const auto branch_llvm = emit_llvm(branch_tir, plan_memory(branch_tir, branch_analysis));
        require(branch_llvm.find("phi i32") != std::string::npos
                    && branch_analysis.functions[0].places[1].mutability == BindingMutability::Mutable
                    && branch_analysis.functions[0].places[2].mutability == BindingMutability::Immutable,
                "branch reassignment lost mutability or PHI merge");

        for (const auto* valid : {
            "def f() -> i32:\n    a: i32 = 1\n    b: i32 = a\n    b = 2\n    b = b + 1\n    return a + b\n",
            "def f() -> i32:\n    a: i32 = 1\n    b: i32 = 1\n    a = 2\n    b = 3\n    return a + b\n",
            "def f() -> i32:\n    a: i32 = 1\n    b: i32 = a + 0\n    a = 2\n    b = 3\n    return a + b\n",
            "def f() -> i32:\n    a: i32 = 1\n    a = a\n    return a\n",
            "def f(flag: bool, a: i32) -> i32:\n    if flag:\n        a = 2\n        return a\n    a = 3\n    return a\n",
            "def f(flag: bool) -> i32:\n    if flag:\n        x: i32 = 1\n        x = 2\n        return x\n    else:\n        x: i32 = 3\n        x = 4\n        return x\n",
            "def f() -> None:\n    a: i64 = -1\n    a = -9223372036854775808\n    b: u32 = 0\n    b = 4294967295\n    c: bool = False\n    c = True\n"})
            (void)compile(valid, OutputKind::Check);

        for (const auto* valid : {
            "def f() -> i32:\n    a: i32 = 1\n    b: i32 = a\n    a = 2\n    b = 3\n    return a + b\n",
            "def f() -> i32:\n    a: i32 = 1\n    b: i32 = a\n    c: i32 = b\n    c = 2\n    a = 3\n    return c\n",
            "def f() -> i32:\n    a: i32 = 1\n    a = 2\n    b: i32 = a\n    b = 3\n    return b\n",
            "def f(a: i32) -> i32:\n    b: i32 = (a)\n    b = 2\n    a = 3\n    return a\n",
            "def f(flag: bool) -> i32:\n    a: i32 = 1\n    b: i32 = a\n    if flag:\n        a = 2\n    else:\n        b = 3\n    return a + b\n",
            "def f() -> None:\n    a: bool = False\n    b: bool = a\n    a = True\n    b = False\n"})
            (void)compile(valid, OutputKind::Check);

        const auto split = analyze_source(
            "def split(a: i32, left: i32, right: i32) -> i32:\n"
            "    b: i32 = a\n    saved: i32 = b\n    a = left\n    b = right\n"
            "    return a + b + saved\n");
        const auto split_tir = lower_tir(split.ast, split.semantics);
        const auto split_analysis = analyze_memory(split_tir);
        const auto& split_places = split_analysis.functions[0].places;
        require(split_places[0].mutability == BindingMutability::Mutable
                    && split_places[3].mutability == BindingMutability::Mutable
                    && split_places[4].mutability == BindingMutability::Immutable
                    && split_places[0].initial_value_group == split_places[3].initial_value_group
                    && split_places[3].initial_value_group == split_places[4].initial_value_group,
                "independent rebinding lost mutability or initialization history");
        const auto split_llvm = emit_llvm(split_tir, plan_memory(split_tir, split_analysis));
        require(split_llvm.find("@llvm.sadd.with.overflow.i32(i32 %1, i32 %2)") != std::string::npos
                    && split_llvm.find(", i32 %0)") != std::string::npos
                    && split_llvm.find("alloca") == std::string::npos
                    && split_llvm.find("memcpy") == std::string::npos,
                "independent rebinding changed saved SSA values or introduced copies");
        for (const bool escaped : {false, true}) {
            auto unsupported = split_analysis;
            if (escaped)
                unsupported.functions[0].places[0].escapes = true;
            else
                unsupported.functions[0].places[0].aliases.push_back(PlaceId{3});
            try {
                (void)plan_memory(split_tir, unsupported);
                throw std::runtime_error("unproven physical alias or escape accepted");
            } catch (const DiagnosticError& error) {
                require(error.kind == DiagnosticKind::Semantic
                            && std::string(error.what()).find("cannot prove register placement") != std::string::npos,
                        "wrong placement diagnostic");
            }
        }
        reject("def f() -> None:\n    x = 1\n", "unknown assignment target");
        reject("def f() -> None:\n    a: i32 = 1\n    a = True\n", "expected i32");
        reject("def f() -> None:\n    a: i32 = 1\n    a = 2147483648\n", "out of range");
        reject("def f() -> None:\n    a: i32 = 1\n    a = print(1)\n", "got None");
        reject("def f(flag: bool) -> None:\n    if flag:\n        a: i32 = 1\n    a = 2\n",
               "unknown assignment target");
        std::cout << "binding inference, independent snapshots, placement and PHI checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
