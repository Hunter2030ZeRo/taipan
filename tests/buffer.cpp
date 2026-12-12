#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"
#include "driver/driver.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void reject(const std::string& source, const char* message) {
    try { (void)taipan::compile(source, taipan::OutputKind::Check); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("unsafe Buffer program accepted");
}
}
int main() {
    try {
        using namespace taipan;
        const std::string initial = "def f() -> None:\n    a: Buffer = Buffer(2)\n    a.write(0, 42)\n    b: Buffer = a\n";
        const auto frontend = analyze_source(initial + "    a = Buffer(1)\n    a.write(0, 7)\n    print(b.read(0))\n    print(a.read(0))\n");
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto analysis = analyze_memory(tir);
        const auto plan = plan_memory(tir, analysis);
        const auto llvm = emit_llvm(tir, plan);
        require(analysis.functions[0].places[0].ownership == Ownership::NonCopy
                && analysis.functions[0].places[1].aliases == std::vector<PlaceId>{PlaceId{0}}
                && plan.functions[0].places[0] == Placement::OwnedHeap, "Non-Copy plan missing");
        require(analysis.functions[0].buffer_writes_checked == 2, "missing direct Buffer write permissions");
        const auto report = compile(initial + "    print(b.read(0))\n    a.write(0, 7)\n", OutputKind::Memory);
        require(report.find("Buffer write permissions checked: 2") != std::string::npos,
                "Buffer permission check is not observable");
        require(llvm.find("__taipan_buffer_alloc") != std::string::npos && llvm.find("__taipan_buffer_free") != std::string::npos
                && llvm.find("memcpy") == std::string::npos && llvm.find("refcount") == std::string::npos,
                "Buffer has no release or introduced implicit copying/RC");
        require(plan.functions[0].buffer_lifetime.has_value() && llvm.find("resource.drop") == std::string::npos,
                "closed straight-line Buffer routine still uses dynamic alias guards");
        require(report.find("physical Buffer certificate: carriers=") != std::string::npos,
                "physical Buffer certificate not reported");
        auto invalid_plan = plan;
        auto& drop = invalid_plan.functions[0].buffer_lifetime->drops.front().front();
        drop.action = drop.action == BufferRelease::Direct ? BufferRelease::Skip : BufferRelease::Direct;
        try {
            (void)emit_llvm(tir, invalid_plan);
            throw std::runtime_error("incorrect physical release certificate reached LLVM lowering");
        } catch (const DiagnosticError& error) {
            require(std::string(error.what()).find("physical Buffer lifetime certificate") != std::string::npos, error.what());
        }
        reject(initial + "    a.write(0, 7)\n    print(b.read(0))\n", "live read reference");
        reject(initial + "    b.write(0, 7)\n", "read-only Buffer");
        (void)compile(initial + "    print(b.read(0))\n    a.write(0, 7)\n", OutputKind::Check);
        (void)compile(initial + "    b = Buffer(3)\n    b.write(0, 9)\n    a.write(0, 7)\n", OutputKind::Check);
        (void)compile("def f(n: i64) -> None:\n    a: Buffer = Buffer(1)\n"
                      "    for i in range(n):\n        saved: Buffer = a\n        a = Buffer(1)\n"
                      "        a.write(0, 7)\n        print(saved.read(0))\n", OutputKind::Check);
        const auto borrowed = analyze_source("def f(a: Buffer) -> Buffer:\n    return a\n");
        const auto borrowed_facts = analyze_memory(lower_tir(borrowed.ast, borrowed.semantics));
        require(borrowed_facts.functions[0].resource_returns.size() == 1
                && borrowed_facts.functions[0].resource_returns[0].parameter == 0, "borrowed Buffer return dependency missing");
        (void)compile("def f() -> Buffer:\n    a: Buffer = Buffer(1)\n    b: Buffer = a\n    return b\n", OutputKind::Check);
        reject("@no_alloc\ndef f() -> None:\n    a: Buffer = Buffer(1)\n", "@no_alloc");
        (void)compile("@no_alloc\ndef f(a: Buffer) -> u32:\n    a.write(0, 9)\n    return a.read(0)\n", OutputKind::Check);
        const std::string mutator = "def change(a: Buffer) -> None:\n    a.write(0, 9)\n";
        const auto changed_frontend = analyze_source(mutator);
        const auto changed_analysis = analyze_memory(lower_tir(changed_frontend.ast, changed_frontend.semantics));
        require(changed_analysis.functions[0].places[0].mutability == BindingMutability::Mutable,
                "Buffer object mutation was reported immutable");
        reject(mutator + initial + "    change(a)\n    print(b.read(0))\n", "live read reference");
        reject(mutator + initial + "    change(b)\n", "read-only Buffer");
        reject("def change(a: Buffer, b: Buffer) -> u32:\n    a.write(0, 9)\n    return b.read(0)\n"
               "def f() -> None:\n    a: Buffer = Buffer(1)\n    print(change(a, a))\n", "live read reference");
        reject("def f(flag: bool) -> None:\n    a: Buffer = Buffer(1)\n    b: Buffer = a\n"
               "    if flag:\n        a.write(0, 1)\n    print(b.read(0))\n", "live read reference");
        reject("def f(n: i64) -> None:\n    a: Buffer = Buffer(1)\n    b: Buffer = a\n"
               "    for i in range(n):\n        print(b.read(0))\n        a.write(0, 1)\n", "live read reference");
        (void)compile("def f(flag: bool) -> None:\n    a: Buffer = Buffer(1)\n    b: Buffer = a\n"
                      "    if flag:\n        a.write(0, 1)\n    else:\n        print(b.read(0))\n", OutputKind::Check);
        auto invalid = tir;
        for (auto& value : invalid.functions[0].values)
            if (auto* builtin = std::get_if<TirBuiltinCall>(&value.kind); builtin && builtin->builtin == BuiltinId::BufferWrite) {
                builtin->arguments.pop_back(); break;
            }
        try { (void)analyze_memory(invalid); throw std::runtime_error("invalid Buffer TIR accepted"); }
        catch (const DiagnosticError& error) { require(std::string(error.what()).find("invalid TIR Buffer access") != std::string::npos, error.what()); }
        std::cout << "Non-Copy references, CFG conflicts, return ownership and LLVM cleanup passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
