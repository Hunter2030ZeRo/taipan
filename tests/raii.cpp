#include "analysis/memory.hpp"
#include "driver/driver.hpp"
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void reject(Tir tir, const char* expected) {
    try { (void)plan_memory(tir, analyze_memory(tir)); }
    catch (const DiagnosticError& error) {
        require(std::string_view(error.what()).find(expected) != std::string_view::npos, error.what());
        return;
    }
    throw std::runtime_error("invalid TIR cleanup was accepted");
}
}
int main() {
    try {
        const std::string source = R"(def scope(input: Buffer, flag: bool) -> None:
    current: auto = Buffer(1)
    if flag:
        saved: auto = current
        current = Buffer(2)
        print(saved.length())
    for i in range(3):
        local: auto = Buffer(3)
        if flag:
            continue
        break
)";
        const auto frontend = analyze_source(source);
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto plan = plan_memory(tir, analyze_memory(tir));
        std::size_t points = 0, values = 0, bindings = 0;
        for (const auto& block : tir.functions[0].blocks) {
            const auto& cleanups = plan.functions[0].cleanups[block.id.value];
            require(cleanups.size() == block.cleanups.size(), "cleanup point lost from memory plan");
            for (const auto& cleanup : cleanups) {
                ++points;
                values += cleanup.values.size();
                bindings += cleanup.places.size();
            }
        }
        require(points >= 5 && values >= 3 && bindings >= 3, "scope/temporary/loop cleanup missing");
        auto invalid = tir;
        invalid.functions[0].blocks[0].cleanups.push_back({1000000, {}, {}});
        reject(invalid, "invalid TIR cleanup position");
        invalid = tir;
        invalid.functions[0].blocks[0].cleanups.front().values = {ValueId{1000000}};
        reject(invalid, "invalid TIR cleanup value");
        invalid = tir;
        invalid.functions[0].blocks[0].cleanups.front().places = {PlaceId{0}};
        reject(invalid, "invalid TIR cleanup binding");
        const auto report = compile(source, OutputKind::Memory);
        require(report.find("RAII cleanup: block") != std::string::npos
            && report.find("retained aliases excluded") != std::string::npos, "cleanup plan is not observable");
        require(report.find("resource carrier availability: checked") != std::string::npos,
                "resource carrier certificate is not observable");
        std::cout << "RAII scope plans, loop exits and invalid cleanup diagnostics passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
