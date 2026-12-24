#include "driver/memory_report.hpp"
#include "analysis/memory.hpp"
#include "taipan/frontend.hpp"

#include <llvm/Support/FormatVariadic.h>
#include <llvm/Support/JSON.h>
#include <algorithm>
#include <map>

namespace taipan {
namespace {
using llvm::json::Array;
using llvm::json::Object;

Object location(const SourceMap& sources, Span span) {
    const auto origin = sources.locate(span);
    return Object{{"path", origin.path}, {"line", origin.line}, {"column", origin.column}};
}

// TIR also has compiler-generated places. Only attach a name when a semantic
// symbol maps to a source binding, even when names shadow each other.
std::map<SymbolId, std::string> binding_names(const FrontendResult& frontend) {
    std::map<SymbolId, std::string> names;
    for (const auto& [id, variable] : frontend.semantics.variables) {
        const auto& kind = frontend.ast.stmt(id).kind;
        if (const auto* decl = std::get_if<AstVariableStmt>(&kind)) names[variable.symbol] = decl->name;
        else if (const auto* loop = std::get_if<AstForStmt>(&kind)) names[variable.symbol] = loop->name;
        else if (const auto* guard = std::get_if<AstWithStmt>(&kind)) names[variable.symbol] = guard->name;
    }
    for (const auto& [id, arms] : frontend.semantics.matches)
        for (const auto& arm : arms) for (const auto& binding : arm.bindings)
            names[binding.variable.symbol] = binding.name;
    return names;
}

Object releases(const FunctionMemoryPlan& plan, bool storage) {
    if (!plan.buffer_lifetime)
        return Object{{"status", storage ? "guarded" : "not_applicable"}};
    std::size_t direct = 0, skip = 0, guarded = 0;
    for (const auto& block : plan.buffer_lifetime->drops)
        for (const auto& drop : block) {
            direct += drop.action == BufferRelease::Direct;
            skip += drop.action == BufferRelease::Skip;
            guarded += drop.action == BufferRelease::Guarded;
        }
    return Object{{"status", "certified"}, {"direct", direct}, {"skipped", skip}, {"guarded", guarded}};
}

Array field_path(const managed::Path& path) {
    Array fields;
    for (auto index : path) fields.push_back(index);
    return fields;
}

Object memory_contract(const TypeStore& types, const TirFunction& function, const FunctionMemoryPlan& plan) {
    Object contract;
    if (!plan.managed_identity) return contract;
    const auto& summary = plan.managed_identity->summary;
    auto inputs = [](const std::vector<managed::Demand>& effects) {
        Array paths;
        for (std::size_t i = 0; i < effects.size(); ++i)
            for (const auto& path : effects[i])
                paths.push_back(Object{{"parameter", i}, {"fields", field_path(path)}});
        return paths;
    };
    contract["accesses"] = inputs(summary.accesses);
    contract["writes"] = inputs(summary.writes);
    Array changes;
    for (const auto& [input, effect] : summary.storage_changes) {
        const char* name = nullptr;
        switch (effect) {
        case managed::StorageEffect::Reallocate: name = "reallocate"; break;
        case managed::StorageEffect::Initialize: name = "initialize"; break;
        case managed::StorageEffect::Replace: name = "replace"; break;
        case managed::StorageEffect::Take: name = "take"; break;
        case managed::StorageEffect::Release: name = "release"; break;
        }
        changes.push_back(Object{{"parameter", input.place}, {"fields", field_path(input.path)}, {"effect", name}});
    }
    contract["storage_changes"] = std::move(changes);
    Array outputs;
    for (const auto& [out, deps] : summary.outputs) {
        const auto type = out.receiver ? function.parameters.front() : function.return_type;
        const bool view = types.get(managed::leaf_type(types, type, out.path)).kind == TypeKind::Slice;
        for (const auto& dep : deps) {
            Object edge{{"target", out.receiver ? "receiver" : "result"}, {"fields", field_path(out.path)},
                        {"kind", !dep.input ? "fresh" : view ? "view" : "alias"}};
            if (dep.input) {
                edge["parameter"] = dep.parameter;
                edge["parameter_fields"] = field_path(dep.path);
            }
            outputs.push_back(std::move(edge));
        }
    }
    contract["outputs"] = std::move(outputs);
    return contract;
}

Array decisions(const SourceMap& sources, const TypeStore& types, const TirFunction& function,
                const FunctionMemoryPlan& memory, const MemoryPlan& plan) {
    Array events;
    for (std::size_t id = 0; id < function.values.size(); ++id) {
        const auto& value = function.values[id];
        auto event = [&](const char* kind) {
            events.push_back(Object{{"kind", kind}, {"location", location(sources, value.span)}});
        };
        if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
            switch (call->builtin) {
            case BuiltinId::BufferRead:
            case BuiltinId::BufferWrite:
                events.push_back(Object{{"kind", call->builtin == BuiltinId::BufferRead ? "buffer_read" : "buffer_write"},
                    {"location", location(sources, value.span)},
                    {"bounds", memory.buffer_bounds && memory.buffer_bounds->direct.contains(id) ? "proven" : "runtime"}});
                break;
            case BuiltinId::VecCreate:
                if (types.is_element_storage(value.type)) event("storage_allocate");
                break;
            case BuiltinId::VecPop:
                if (types.is_element_storage(function.values.at(call->arguments.front().value).type)) event("storage_take");
                break;
            case BuiltinId::StorageRelease: event("storage_release"); break;
            case BuiltinId::StorageReallocate: event("storage_reallocate"); break;
            case BuiltinId::StorageInitialize: event("storage_initialize"); [[fallthrough]];
            case BuiltinId::VecAppend:
            case BuiltinId::VecWrite:
                if (memory.managed_identity && memory.managed_identity->boxes.moves.contains(id))
                    event("vec_adopt");
                break;
            case BuiltinId::VecRead:
                if (memory.managed_identity && memory.managed_identity->boxes.pins.contains(call->arguments.front().value))
                    event("vec_borrow");
                break;
            case BuiltinId::BoxCreate:
            case BuiltinId::BoxGet:
                if (const auto& cert = memory.managed_identity) {
                    if (cert->boxes.moves.contains(id))
                        event(call->builtin == BuiltinId::BoxCreate ? "box_adopt" : "box_extract");
                    else if (call->builtin == BuiltinId::BoxGet && cert->boxes.pins.contains(call->arguments.front().value))
                        event("box_borrow");
                }
                break;
            case BuiltinId::SyncRead: event("shared_lock"); break;
            case BuiltinId::SyncWrite: event("exclusive_lock"); break;
            default: break;
            }
        } else if (std::holds_alternative<TirTaskJoin>(value.kind)) {
            event("explicit_join");
        } else if (std::holds_alternative<TirTaskCreate>(value.kind) && plan.automatic_task_joins.contains(value.span)) {
            event("possible_automatic_join");
        }
    }
    return events;
}
}

std::string memory_report_json(const FrontendResult& frontend, const Tir& tir,
                               const Analysis& analysis, const MemoryPlan& plan) {
    const auto names = binding_names(frontend);
    Array functions;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& declaration = frontend.ast.function(function.id);
        const auto& facts = analysis.functions.at(i);
        const auto& memory = plan.functions.at(i);
        Array bindings;
        for (std::size_t j = 0; j < function.places.size(); ++j) {
            const auto& place = function.places[j];
            const auto& fact = facts.places.at(j);
            const auto name = names.find(place.symbol);
            Array aliases;
            for (auto alias : fact.aliases) aliases.push_back(alias.value);
            bindings.push_back(Object{
                {"id", j}, {"name", place.parameter ? declaration.parameters.at(*place.parameter).name
                                                     : name == names.end() ? std::string{} : name->second},
                {"type", std::string(tir.types.name(place.type))}, {"location", location(frontend.sources, place.span)},
                {"mutable", fact.mutability == BindingMutability::Mutable},
                {"storage", tir.types.get(place.type).kind == TypeKind::Slice ? "borrowed view"
                            : memory.places.at(j) == Placement::OwnedHeap ? "managed"
                            : memory.places.at(j) == Placement::Stack ? "stack" : "register"},
                {"initial_group", fact.initial_value_group.value}, {"aliases", std::move(aliases)},
                {"last_read_instruction", fact.last_read ? llvm::json::Value(*fact.last_read) : llvm::json::Value(nullptr)}});
        }
        std::size_t cleanups = 0;
        for (const auto& block : memory.cleanups) cleanups += block.size();
        Array lock_borrows;
        if (memory.managed_identity) for (const auto& loan : memory.managed_identity->summary.lock_borrows) {
            Array row, source;
            for (auto field : loan.field) row.push_back(field);
            for (auto field : loan.path) source.push_back(field);
            Object edge{{"lock", loan.lock}, {"fields", std::move(row)},
                {"parameter", loan.source}, {"parameter_fields", std::move(source)}};
            if (!loan.lock_path.empty()) {
                Array path;
                for (auto field : loan.lock_path) path.push_back(field);
                edge["lock_fields"] = std::move(path);
            }
            lock_borrows.push_back(std::move(edge));
        }
        Array dependencies;
        for (const auto parameter : facts.slice_return_parameters)
            dependencies.push_back(Object{{"kind", "slice"}, {"parameter", parameter}});
        for (const auto& dependency : facts.resource_returns) {
            Array result_path, source_path;
            for (const auto field : dependency.result_fields) result_path.push_back(field);
            for (const auto field : dependency.parameter_fields) source_path.push_back(field);
            dependencies.push_back(Object{{"kind", dependency.receiver ? "receiver" : "result"},
                {"parameter", dependency.parameter}, {"fields", std::move(result_path)},
                {"parameter_fields", std::move(source_path)}});
        }
        auto managed = [&](const auto& item) { return tir.types.has_mutable_resource(item.type); };
        const bool storage = std::ranges::any_of(function.places, managed) || std::ranges::any_of(function.values, managed);
        functions.push_back(Object{
            {"name", function.name}, {"location", location(frontend.sources, declaration.span)},
            {"foreign", function.foreign.has_value()}, {"may_allocate", facts.effects.may_allocate},
            {"may_spawn", facts.effects.may_spawn}, {"may_suspend", facts.effects.may_suspend},
            {"bindings", std::move(bindings)}, {"cleanup_points", cleanups},
            {"memory_contract", memory_contract(tir.types, function, memory)},
            {"dependencies", std::move(dependencies)}, {"lock_borrows", std::move(lock_borrows)},
            {"writes_checked", facts.buffer_writes_checked}, {"releases", releases(memory, storage)},
            {"decisions", decisions(frontend.sources, tir.types, function, memory, plan)}});
    }
    return llvm::formatv("{0}\n", llvm::json::Value(Object{
        {"version", 1}, {"engine", "libmemprove"}, {"source", frontend.sources.files.front().path},
        {"lean_checked_initialization_rules", has_verified_initialization_rules()},
        {"functions", std::move(functions)}})).str();
}
}
