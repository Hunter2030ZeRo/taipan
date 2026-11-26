#include "analysis/memory.hpp"
#include "taipan/frontend.hpp"
#include <iostream>
#include <stdexcept>
#include <atomic>
#include <barrier>
#include <thread>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    try {
        using namespace taipan;
        require(has_verified_initialization_rules() == bool(MEMPROVE_EXPECT_VERIFIED_RULES),
                "incorrect build-time proof verification status");
        const auto front = analyze_source(
            "def f(flag: bool, n: i64) -> i64:\n"
            "    x: i64 = 1\n"
            "    if flag:\n"
            "        y: i64 = x\n"
            "        x = y + 2\n"
            "    while x < n:\n"
            "        x = x + 1\n"
            "    return x\n");
        const auto tir = lower_tir(front.ast, front.semantics);
        const auto analysis = analyze_memory(tir);
        // Exercise the stateless checker from independent caller threads.
        // Construct a certificate without invoking the planner's proof gate.
        MemoryPlan initial;
        for (const auto& facts : analysis.functions) {
            FunctionMemoryPlan memory;
            for (const auto& block : facts.blocks)
                memory.initialized_in.push_back(block.initialized_in);
            initial.functions.push_back(std::move(memory));
        }
        auto forged = initial;
        forged.functions[0].initialized_in.at(tir.functions[0].entry.value)[2] = true;
        std::atomic<bool> concurrent_ok{true};
        std::barrier launch(4);
        std::vector<std::thread> workers;
        for (unsigned i = 0; i < 4; ++i)
            workers.emplace_back([&] {
                launch.arrive_and_wait();
                try {
                    for (unsigned j = 0; j < 20; ++j)
                        if (!verify_initialization(tir, initial) || verify_initialization(tir, forged))
                            concurrent_ok = false;
                } catch (...) { concurrent_ok = false; }
            });
        for (auto& worker : workers) worker.join();
        require(concurrent_ok, "concurrent certificate validation failed");
        const auto plan = plan_memory(tir, analysis);
        require(verify_initialization(tir, plan), "valid CFG certificate rejected");
        const auto& function = tir.functions.at(0);
        auto invalid = plan;
        auto& entry = invalid.functions[0].initialized_in.at(function.entry.value);
        entry[2] = true; // x is a non-parameter: entry cannot assert it as initialized.
        require(!verify_initialization(tir, invalid), "forged entry fact accepted");
        invalid = plan;
        invalid.functions[0].initialized_in.pop_back();
        require(!verify_initialization(tir, invalid), "truncated certificate accepted");
        invalid = plan;
        // y is initialized on only one branch. Claim it on every block.
        for (auto& facts : invalid.functions[0].initialized_in) facts[3] = true;
        invalid.functions[0].initialized_in.at(function.entry.value)[3] = false;
        require(!verify_initialization(tir, invalid), "forged join fact accepted");
        auto changed = tir;
        // Add a read of a local before its initializer, using otherwise valid TIR IDs.
        auto& f = changed.functions[0];
        const ValueId read{static_cast<std::uint32_t>(f.values.size())};
        f.values.push_back({TirRead{PlaceId{2}}, f.places[2].type, {}});
        f.blocks[f.entry.value].instructions.insert(f.blocks[f.entry.value].instructions.begin(), read);
        require(!verify_initialization(changed, plan), "uninitialized read accepted");
        changed = tir;
        auto& addressed = changed.functions[0];
        const ValueId address{static_cast<std::uint32_t>(addressed.values.size())};
        const auto ptr = changed.types.pointer_type(addressed.places[2].type);
        addressed.values.push_back({TirAddress{PlaceId{2}, {}}, ptr, {}});
        addressed.blocks[addressed.entry.value].instructions.insert(addressed.blocks[addressed.entry.value].instructions.begin(), address);
        require(!verify_initialization(changed, plan), "address of uninitialized binding accepted");
        std::cout << "memprove initialization certificate checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
