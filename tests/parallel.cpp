#include "driver/driver.hpp"
#include "analysis/memory.hpp"
#include "ir/tir.hpp"
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string workload(unsigned functions, unsigned steps) {
    std::string source;
    for (unsigned i = 0; i < functions; ++i) {
        source += "def work" + std::to_string(i) + "(a: i64) -> i64:\n    x: i64 = a\n";
        for (unsigned j = 0; j < steps; ++j) source += "    x = (x ^ " + std::to_string(j) + ") + 1\n";
        source += "    return x\n";
    }
    return source;
}
}
int main() {
    try {
        using namespace taipan;
        auto check = [&](const std::string& source, unsigned limit, bool expected_parallel) {
            const auto frontend = analyze_source(source);
            const auto tir = lower_tir(frontend.ast, frontend.semantics);
            unsigned workers = 0;
            (void)analyze_memory(tir, {limit, &workers});
            require(workers >= 1 && workers <= limit, "analysis exceeded its budget");
            require((workers > 1) == expected_parallel, "incorrect adaptive analysis choice");
            CompileOptions serial, parallel;
            serial.threads = 1;
            parallel.threads = limit;
            require(compile(source, OutputKind::Memory, {}, serial) == compile(source, OutputKind::Memory, {}, parallel), "parallel memory report changed");
            require(compile(source, OutputKind::Llvm, {}, serial) == compile(source, OutputKind::Llvm, {}, parallel), "parallel LLVM IR changed");
        };
        check(workload(4, 4), 8, false);
        check(workload(64, 48), 4, true);
        check(workload(64, 48), 1, false);
        check(workload(2, 512), 4, true);
        // Enough total work, but only one substantial independent job.
        check(workload(1, 1024) + workload(0, 0), 8, false);
        const auto frontend = analyze_source(workload(64, 48));
        auto invalid = lower_tir(frontend.ast, frontend.semantics);
        for (const auto index : {3U, 17U}) {
            auto& value = invalid.functions[index].values.front();
            value.kind = TirChar{55296};
            value.type = invalid.types.character();
        }
        auto diagnostic = [&](unsigned threads) {
            try { (void)analyze_memory(invalid, {threads}); }
            catch (const DiagnosticError& error) {
                require(std::string(error.what()) == "invalid TIR char literal", "unexpected diagnostic");
                return error.span;
            }
            throw std::runtime_error("invalid TIR was accepted");
        };
        const auto serial_error = diagnostic(1), parallel_error = diagnostic(4);
        require(serial_error.start == parallel_error.start && serial_error.end == parallel_error.end,
                "parallel diagnostics changed first-error order");
        std::cout << "adaptive parallel analysis and deterministic reports passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
