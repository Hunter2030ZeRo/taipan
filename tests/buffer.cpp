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
        const auto& bounds = plan.functions[0].buffer_bounds;
        require(bounds && bounds->direct.size() == 4 && verify_buffer_bounds(tir, plan),
                "constant accesses through a saved binding should be proven");
        require(llvm.find("__taipan_buffer_read") == std::string::npos
                && llvm.find("__taipan_buffer_write") == std::string::npos, "proven operations still call the runtime");
        auto guarded = plan;
        guarded.functions[0].buffer_bounds.reset();
        require(emit_llvm(tir, guarded).find("__taipan_buffer_read") != std::string::npos,
                "missing evidence did not restore a checked read");
        auto stale = tir;
        for (auto& value : stale.functions[0].values)
            if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && op->builtin == BuiltinId::BufferWrite)
                stale.functions[0].values[op->arguments[2].value].kind = TirInteger{256};
        require(!verify_buffer_bounds(stale, plan), "stale byte value evidence accepted");

        const auto frames = analyze_source(R"(from std.concurrent import Task, Executor
from alloc import Box
def observe(a: Box[i32], b: Box[i32]) -> i32:
    return *a + *b
def main() -> None:
    local: auto = Executor(mode="local")
    item: auto = Box[i32](21)
    job: auto = Task(observe, item, item, executor=local)
    item = Box[i32](7)
    assert(job.join() == 42)
    assert(*item == 7)
)");
        const auto task_ir = lower_tir(frames.ast, frames.semantics);
        auto task_memory = plan_memory(task_ir, analyze_memory(task_ir));
        require(task_memory.functions[1].buffer_lifetime.has_value()
                && emit_llvm(task_ir, task_memory).find("resource.drop") == std::string::npos,
                "straight-line Task join retained dynamic alias guards");
        task_memory.functions[1].buffer_lifetime.reset();
        require(emit_llvm(task_ir, task_memory).find("resource.drop") != std::string::npos,
                "missing Task frame certificate did not restore guarded cleanup");

        const auto uncertain = analyze_source(
            "def read(i: i64) -> u32:\n    b: auto = Buffer(3)\n    return b.read(i)\n");
        const auto dynamic = lower_tir(uncertain.ast, uncertain.semantics);
        auto forged = plan_memory(dynamic, analyze_memory(dynamic));
        auto& proof = forged.functions[0].buffer_bounds.value();
        require(proof.direct.empty(), "unknown index was assumed safe");
        for (std::uint32_t i = 0; i < dynamic.functions[0].values.size(); ++i)
            if (const auto* op = std::get_if<TirBuiltinCall>(&dynamic.functions[0].values[i].kind);
                op && op->builtin == BuiltinId::BufferRead) proof.direct.insert(i);
        try {
            (void)emit_llvm(dynamic, forged);
            throw std::runtime_error("forged direct Buffer read accepted by LLVM");
        } catch (const DiagnosticError& error) {
            require(std::string(error.what()).find("Buffer bounds certificate") != std::string::npos, error.what());
        }
        const auto loop_source = analyze_source(
            "def loop() -> None:\n    b: auto = Buffer(3)\n    for i in range(3):\n        b.write(i, 7)\n");
        const auto loop = lower_tir(loop_source.ast, loop_source.semantics);
        auto loop_plan = plan_memory(loop, analyze_memory(loop));
        auto& loop_bounds = loop_plan.functions[0].buffer_bounds.value();
        require(loop_bounds.direct.size() == 1, "range guard did not prove write");
        const auto flow = analyze_control_flow(loop.functions[0]);
        bool changed = false;
        for (const auto& block : loop.functions[0].blocks) {
            if (flow.predecessors[block.id.value].size() < 2) continue;
            auto& entry = loop_bounds.incoming[block.id.value];
            if (entry.empty()) continue;
            // Forcing the header to cover only iteration zero must fail replay.
            const auto saved = entry;
            for (auto& fact : entry) if (fact.lo == 0 && fact.hi > 0) fact.hi = 0;
            if (entry != saved && !verify_buffer_bounds(loop, loop_plan)) { changed = true; break; }
            entry = saved;
        }
        require(changed, "forged loop invariant accepted");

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
