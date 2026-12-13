#include "analysis/memory.hpp"
#include "taipan/support/diagnostic.hpp"
#include <set>

namespace taipan {
namespace {
struct Origin { std::size_t root, depth{}; auto operator<=>(const Origin&) const = default; };
using Origins = std::set<Origin>;
struct Stored { Origin target, source; auto operator<=>(const Stored&) const = default; };
struct PointerSummary { Origins returned, written, deallocated; std::set<Stored> stored; bool operator==(const PointerSummary&) const = default; };
bool merge(Origins& target, const Origins& source) {
    const auto before = target.size(); target.insert(source.begin(), source.end()); return before != target.size();
}
}

void analyze_pointers(const Tir& tir, Analysis& analysis) {
    std::vector<PointerSummary> summaries(tir.functions.size());
    auto pointer = [&](TypeId type) { return tir.types.get(type).kind == TypeKind::Pointer; };
    for (const auto& function : tir.functions) if (function.foreign) {
        auto& summary = summaries[function.id.value];
        for (std::size_t i = 0; i < function.parameters.size(); ++i) if (pointer(function.parameters[i])) {
            const auto contract = function.foreign_contracts.empty() ? ForeignParameterContract{} : function.foreign_contracts.at(i);
            auto current = function.parameters[i];
            for (std::size_t depth = 0; pointer(current); ++depth) {
                if (contract.access != ForeignAccess::Read) summary.written.insert({i, depth});
                if (!contract.noescape && pointer(function.return_type)) summary.returned.insert({i, depth});
                const auto target = tir.types.get(current).parameters.front();
                if (contract.access != ForeignAccess::Read && pointer(target)) for (std::size_t j = 0; j < function.parameters.size(); ++j) {
                    auto source = function.parameters[j];
                    for (std::size_t source_depth = 0; pointer(source); ++source_depth) {
                        if (source == target && (function.foreign_contracts.empty() || !function.foreign_contracts.at(j).noescape)) summary.stored.insert(Stored{{i, depth}, {j, source_depth}});
                        source = tir.types.get(source).parameters.front();
                    }
                }
                current = target;
            }
        }
    }
    bool changed;
    do {
        changed = false;
        for (const auto& function : tir.functions) {
            if (function.foreign) continue;
            const auto pc = function.places.size();
            std::vector<Origins> places(pc), values(function.values.size());
            for (std::size_t i = 0; i < pc; ++i)
                if (pointer(function.places[i].type) && function.places[i].parameter)
                    places[i].insert({pc + *function.places[i].parameter});
            PointerSummary summary;
            bool local_changed;
            auto write = [&](const Origins& roots) {
                for (const auto origin : roots) {
                    if (origin.root < pc) analysis.functions[function.id.value].places[origin.root].mutability = BindingMutability::Mutable;
                    else summary.written.insert({origin.root - pc, origin.depth});
                }
            };
            auto deallocate = [&](const Origins& roots, Span span) {
                for (const auto origin : roots) {
                    if (origin.root < pc)
                        throw DiagnosticError(DiagnosticKind::Semantic, "cannot deallocate function-local storage", span);
                    summary.deallocated.insert({origin.root - pc, origin.depth});
                }
            };
            auto follow = [&](Origins roots, std::size_t depth) {
                for (std::size_t i = 0; i < depth; ++i) {
                    Origins next;
                    for (const auto origin : roots) {
                        if (origin.root < pc) merge(next, places[origin.root]);
                        else next.insert({origin.root, origin.depth + 1});
                    }
                    roots = std::move(next);
                }
                return roots;
            };
            auto store_origins = [&](const Origins& targets, const Origins& source, Span span, bool& progress) {
                for (const auto target : targets) {
                    if (target.root < pc) progress |= merge(places[target.root], source);
                    else for (const auto origin : source) {
                        if (origin.root < pc) throw DiagnosticError(DiagnosticKind::Semantic, "local pointer escapes through an indirect store or pointer call", span);
                        summary.stored.insert(Stored{{target.root - pc, target.depth}, {origin.root - pc, origin.depth}});
                    }
                }
            };
            do {
                local_changed = false;
                for (const auto& block : function.blocks) for (const auto& instruction : block.instructions) {
                    if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                        if (pointer(function.places[assign->place.value].type)) local_changed |= merge(places[assign->place.value], values[assign->value.value]);
                    } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                        const auto& target = values[store->pointer.value];
                        write(target);
                        if (pointer(function.values[store->value.value].type)) {
                            const auto& source = values[store->value.value];
                            store_origins(target, source, store->span, local_changed);
                        }
                    } else {
                        const auto id = std::get<ValueId>(instruction);
                        const auto& value = function.values[id.value];
                        Origins roots;
                        if (const auto* address = std::get_if<TirAddress>(&value.kind)) roots.insert({address->place.value});
                        else if (const auto* read = std::get_if<TirRead>(&value.kind); read && pointer(value.type)) roots = places[read->place.value];
                        else if (const auto* load = std::get_if<TirLoad>(&value.kind); load && pointer(value.type)) {
                            roots = follow(values[load->pointer.value], 1);
                        } else if (const auto* builtin = std::get_if<TirBuiltinCall>(&value.kind)) {
                            auto first = [&]() -> const Origins& { return values.at(builtin->arguments.at(0).value); };
                            if (builtin->builtin == BuiltinId::PtrOffset) roots = first();
                            if (builtin->builtin == BuiltinId::MemCopy || builtin->builtin == BuiltinId::MemFill) write(first());
                            if (builtin->builtin == BuiltinId::AllocDeallocate) deallocate(first(), value.span);
                        } else if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                            const auto& callee = summaries.at(call->function.value);
                            auto argument = [&](Origin path) { return follow(values.at(call->arguments.at(path.root).value), path.depth); };
                            for (const auto path : callee.returned) merge(roots, argument(path));
                            for (const auto path : callee.written) write(argument(path));
                            for (const auto path : callee.deallocated) deallocate(argument(path), value.span);
                            for (const auto& edge : callee.stored) store_origins(argument(edge.target), argument(edge.source), value.span, local_changed);
                        }
                        if (pointer(value.type)) local_changed |= merge(values[id.value], roots);
                    }
                }
            } while (local_changed);
            for (const auto& block : function.blocks)
                if (const auto* returned = std::get_if<TirReturn>(&block.terminator); returned && returned->value && pointer(function.return_type))
                    for (const auto origin : values[returned->value->value]) {
                        if (origin.root < pc) throw DiagnosticError(DiagnosticKind::Semantic, "cannot return a pointer to function-local storage", function.values[returned->value->value].span);
                        summary.returned.insert({origin.root - pc, origin.depth});
                    }
            if (summary != summaries[function.id.value]) { summaries[function.id.value] = std::move(summary); changed = true; }
        }
    } while (changed);
}
}
