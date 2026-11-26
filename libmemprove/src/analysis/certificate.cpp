#include "analysis/memory.hpp"
#include "initialization_rules.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {
namespace {
enum class Op : unsigned { Read = 0, Write = 1 };

constexpr bool implies(bool known, bool actual) {
    return initialization_rules::implications[known][actual];
}

constexpr std::optional<bool> advance(bool initialized, Op op) {
    const auto next = initialization_rules::transitions[initialized][static_cast<unsigned>(op)];
    if (next > 1) return std::nullopt;
    return next == 1;
}

bool apply(std::vector<bool>& facts, PlaceId place, Op op) {
    if (place.value >= facts.size()) return false;
    const auto next = advance(facts[place.value], op);
    if (!next.has_value()) return false;
    facts[place.value] = *next;
    return true;
}
}

bool has_verified_initialization_rules() noexcept {
#ifdef TAIPAN_MEMPROVE_VERIFIED_RULES
    return true;
#else
    return false;
#endif
}

bool verify_initialization(const Tir& tir, const MemoryPlan& plan) {
    if (plan.functions.size() != tir.functions.size()) return false;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& initialized = plan.functions[i].initialized_in;
        if (function.foreign) {
            if (!function.blocks.empty() || !initialized.empty()) return false;
            continue;
        }
        if (initialized.size() != function.blocks.size()) return false;
        const auto count = function.places.size();
        for (const auto& facts : initialized)
            if (facts.size() != count) return false;
        TirControlFlow flow;
        try { flow = analyze_control_flow(function); }
        catch (const DiagnosticError&) { return false; }

        // Every claim at entry must be justified by an initialized parameter.
        for (std::size_t p = 0; p < count; ++p) {
            const auto parameter = function.places[p].parameter;
            if (parameter && (*parameter >= function.parameters.size() ||
                function.places[p].type != function.parameters[*parameter])) return false;
            if (!implies(initialized[function.entry.value][p], parameter.has_value())) return false;
        }
        // Fold the proved transitions directly over the ordered instructions.
        // Writes generate initialization; direct reads and addresses require it.
        // Heap contents, raw pointer dereferences and lifetimes are separate obligations.
        for (const auto& block : function.blocks) {
            auto exit = initialized[block.id.value];
            for (const auto& instruction : block.instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    if (!apply(exit, assign->place, Op::Write)) return false;
                } else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                    if (id->value >= function.values.size()) return false;
                    const auto& value = function.values[id->value].kind;
                    std::optional<PlaceId> place;
                    if (const auto* read = std::get_if<TirRead>(&value)) place = read->place;
                    else if (const auto* address = std::get_if<TirAddress>(&value)) place = address->place;
                    if (place && !apply(exit, *place, Op::Read)) return false;
                }
            }
            for (const auto successor : flow.successors[block.id.value])
                for (std::size_t p = 0; p < count; ++p)
                    if (!implies(initialized[successor.value][p], exit[p])) return false;
        }
    }
    return true;
}
}
