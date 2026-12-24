#include "analysis/memory.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/array.h"
#include "permission_rules.hpp"
#include "container_rules.hpp"
#include "operands.hpp"
#include <algorithm>
#include <map>
#include <set>

namespace taipan {
bool managed::exclusive_lock(const TypeStore& types, TypeId payload, bool writing) {
    return container_rules::exclusive_lock[types.native_vector(payload)][writing];
}

bool managed::exclusive_capture(const TypeStore& types, TypeId kind) {
    if (types.get(kind).kind == TypeKind::Slice)
        return types.has_native(types.vector_base(types.get(kind).parameters.front()));
    return types.native_vector(kind)
        || (types.is_box(kind) && types.native_vector(types.get(kind).parameters.front()));
}

namespace {
using namespace managed;
template<class T> bool merge(std::set<T>& target, const std::set<T>& source) {
    const auto size = target.size(); target.insert(source.begin(), source.end()); return size != target.size();
}
template<class T> bool merge(std::map<Path, std::set<T>>& target, const std::map<Path, std::set<T>>& source) {
    bool changed = false;
    for (const auto& [path, values] : source) changed |= merge(target[path], values);
    return changed;
}
template<class T> const T& at(const std::map<Path, T>& source, const Path& path) {
    static const T empty{};
    const auto found = source.find(path); return found == source.end() ? empty : found->second;
}
template<class T> bool included(const std::set<T>& a, const std::set<T>& b) {
    return std::includes(b.begin(), b.end(), a.begin(), a.end());
}
template<class K, class T> bool included(const std::map<K, T>& a, const std::map<K, T>& b) {
    for (const auto& [key, items] : a) {
        if (items.empty()) continue;
        const auto found = b.find(key);
        if (found == b.end() || !included(items, found->second)) return false;
    }
    return true;
}
template<class T> bool included(const std::vector<T>& a, const std::vector<T>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (!included(a[i], b[i])) return false;
    return true;
}
bool included(const State& a, const State& b) {
    return included(a.values, b.values) && included(a.owners, b.owners) && included(a.lock_views, b.lock_views);
}
bool included(const Live& a, const Live& b) {
    return included(a.places, b.places) && included(a.values, b.values);
}
bool included(const Summary& a, const Summary& b) {
    return included(a.storage_changes, b.storage_changes)
        && included(a.outputs, b.outputs) && included(a.lock_borrows, b.lock_borrows)
        && included(a.lock_conflicts, b.lock_conflicts)
        && included(a.accesses, b.accesses) && included(a.writes, b.writes);
}
void check(bool condition) {
    if (!condition) throw DiagnosticError(DiagnosticKind::Internal, "invalid managed identity facts", {});
}
bool prefix(const Path& path, std::uint32_t field) { return !path.empty() && path.front() == field; }
Path prepend(std::uint32_t field, Path path) { path.insert(path.begin(), field); return path; }
template<class T> std::map<Path, T> field(const std::map<Path, T>& source, std::uint32_t index) {
    std::map<Path, T> result;
    for (const auto& [path, values] : source) if (prefix(path, index)) result.emplace(Path(path.begin() + 1, path.end()), values);
    return result;
}
template<class T> void insert_field(std::map<Path, T>& target, const std::map<Path, T>& value, std::uint32_t index) {
    for (const auto& [path, values] : value) target[prepend(index, path)] = values;
}
template<class T> void erase_field(std::map<Path, T>& target, std::uint32_t index) {
    for (auto it = target.begin(); it != target.end();) if (prefix(it->first, index)) it = target.erase(it); else ++it;
}
struct Shapes {
    const TypeStore& types;
    std::map<TypeId, std::map<Path, TypeId>> cache;
    std::map<std::size_t, std::map<std::size_t, ValueId>> guard_owners;
    const std::map<Path, TypeId>& get(TypeId id) {
        if (const auto found = cache.find(id); found != cache.end()) return found->second;
        auto& result = cache[id];
        const auto& type = types.get(id);
        // Keep the owning handle at {}. Nonempty paths summarize the
        // possible backings of each borrowed field across all live rows.
        if ((types.is_vec(id) || types.wraps_vector(id) || type.kind == TypeKind::Slice)
            && types.contains_slice(type.parameters.front()))
            for (const auto& [path, kind] : get(type.parameters.front()))
                if (!path.empty() && types.get(kind).kind == TypeKind::Slice) result.emplace(path, kind);
        if (types.is_storage(id) || type.resource || type.kind == TypeKind::Pointer || type.kind == TypeKind::Slice) result.emplace(Path{}, id);
        else if (types.is_buffer_array(id)) {
            // Paths and LLVM extractvalue both use 32-bit field indices.
            if (*type.array_length > UINT32_MAX)
                throw DiagnosticError(DiagnosticKind::Semantic, "managed array exceeds the field index range", {});
            for (std::uint32_t i = 0; i < *type.array_length; ++i)
                result.emplace(Path{i}, types.buffer());
        } else if (type.kind == TypeKind::Struct || types.is_sum(id))
            for (std::uint32_t i = 0; i < type.parameters.size(); ++i)
                for (const auto& [path, kind] : get(type.parameters[i])) result.emplace(prepend(i, path), kind);
        return result;
    }
};
// Use the same projection for origins, alias edges and backwards demand.
// A dynamic index may read any element. A dynamic update preserves each
// previous element as a possibility in addition to its replacement.
using Sources = std::vector<std::pair<ValueId, Path>>;
Sources array_sources(const TypeStore& types, const TirFunction& f, const TirValue& value, const Path& path) {
    auto position = [&](ValueId array, ValueId index) -> std::optional<std::uint32_t> {
        const auto& v = f.values[index.value];
        const auto* neg = std::get_if<TirNegate>(&v.kind);
        const auto* n = std::get_if<TirInteger>(neg ? &f.values[neg->operand.value].kind : &v.kind);
        std::uint64_t result;
        if (n && taipan_array_index(neg ? 0 - n->value : n->value, types.integer_width(v.type),
                types.integer_signed(v.type), *types.get(f.values[array.value].type).array_length, &result))
            return static_cast<std::uint32_t>(result);
        return {};
    };
    Sources sources;
    if (const auto* array = std::get_if<TirArray>(&value.kind)) {
        sources.emplace_back(array->elements.at(path.front()), Path{});
    } else if (const auto* read = std::get_if<TirArrayIndex>(&value.kind)) {
        if (auto i = position(read->object, read->index)) sources.emplace_back(read->object, Path{*i});
        else for (std::uint32_t i = 0; i < *types.get(f.values[read->object.value].type).array_length; ++i)
            sources.emplace_back(read->object, Path{i});
    } else if (const auto* update = std::get_if<TirArrayUpdate>(&value.kind)) {
        const auto i = position(update->object, update->index);
        if (container_rules::selected[i.has_value()][i != path.front()]) sources.emplace_back(update->object, path);
        if (container_rules::selected[i.has_value()][i == path.front()]) sources.emplace_back(update->value, Path{});
    }
    return sources;
}
bool array_operation(const TirValue& v) {
    return std::holds_alternative<TirArray>(v.kind) || std::holds_alternative<TirArrayIndex>(v.kind)
        || std::holds_alternative<TirArrayUpdate>(v.kind);
}
bool vector_store(const TirBuiltinCall& op) {
    return storage_action(op.builtin) == StorageAction::StoreElement;
}
bool vector_load(const TirBuiltinCall& op) {
    const auto action = storage_action(op.builtin);
    return action == StorageAction::LoadElement || action == StorageAction::TakeElement;
}
// A nested vector with native descendants is itself the indivisible
// resource. The record walk still clones ordinary fields separately.
bool native_leaf(const TypeStore& types, TypeId id) {
    return types.get(id).resource || types.native_vector(id);
}
std::optional<ValueId> indexed_source(const TirValue& value) {
    if (const auto* item = std::get_if<TirSliceIndex>(&value.kind)) return item->object;
    if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && storage_action(op->builtin) == StorageAction::LoadElement)
        return op->arguments.front();
    return {};
}
// Only the non-owning field paths pass through a wrapper. The handle
// itself has a new identity on creation, acquisition and detachment.
std::optional<ValueId> view_source(const TirValue& value) {
    if (const auto source = indexed_source(value)) return source;
    if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind)) {
        if (op->builtin == BuiltinId::SyncReplace) return op->arguments.back();
        if (vector_load(*op) || op->builtin == BuiltinId::BoxCreate || op->builtin == BuiltinId::BoxGet
            || op->builtin == BuiltinId::SyncCreate || op->builtin == BuiltinId::SyncRead
            || op->builtin == BuiltinId::SyncWrite) return op->arguments.front();
    }
    return {};
}

// A with binding is a distinct place initialized by exactly one acquire.
// Writes through it also extend the lifetime requirements of its lock.
std::optional<ValueId> guard_owner(const TirFunction& f, const TirBuiltinCall& op, Shapes& shapes) {
    if (!vector_store(op) && op.builtin != BuiltinId::SyncReplace) return {};
    const auto target = op.arguments.front();
    if (!shapes.types.contains_slice(f.values[target.value].type)) return {};
    if (op.builtin == BuiltinId::SyncReplace) return target;
    const auto* read = std::get_if<TirRead>(&f.values[target.value].kind);
    if (!read) return {};
    auto [entry, inserted] = shapes.guard_owners.try_emplace(f.id.value);
    if (inserted) {
        for (const auto& block : f.blocks) for (const auto& instruction : block.instructions) {
            const auto* assign = std::get_if<TirAssign>(&instruction);
            if (!assign) continue;
            const auto* acquire = std::get_if<TirBuiltinCall>(&f.values[assign->value.value].kind);
            if (acquire && acquire->builtin == BuiltinId::SyncWrite)
                entry->second.emplace(assign->place.value, acquire->arguments.front());
        }
    }
    const auto found = entry->second.find(read->place.value);
    if (found == entry->second.end()) return {};
    return found->second;
}

Path joined(Path prefix, const Path& suffix) {
    prefix.insert(prefix.end(), suffix.begin(), suffix.end());
    return prefix;
}

// A lock can occur at any record depth. Its owning handle and the
// synthetic row paths share a prefix, but only the former is storage.
bool lock_view(Shapes& shapes, TypeId type, const Path& path) {
    Path prefix;
    const auto& leaves = shapes.get(type);
    for (auto field : path) {
        if (auto it = leaves.find(prefix); it != leaves.end() && shapes.types.is_lock(it->second)) return true;
        prefix.push_back(field);
    }
    return false;
}

template<class Record>
void view_stores(const TirFunction& f, const TirValue& value, Shapes& shapes,
                 const std::vector<Summary>& summaries, Record record) {
    auto apply = [&](const auto& call) {
        for (const auto& loan : summaries.at(call.function.value).lock_borrows)
            record(call.arguments.at(loan.lock), loan.lock_path, loan.field,
                   call.arguments.at(loan.source), loan.path);
    };
    if (const auto* call = std::get_if<TirCall>(&value.kind)) return apply(*call);
    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) return apply(*task);
    const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
    if (!op) return;
    auto update = [&](ValueId id) {
        const auto type = f.values[id.value].type;
        if (!shapes.types.contains_slice(type)) return;
        for (const auto& [path, kind] : shapes.get(type))
            if (!path.empty()) record(id, Path{}, path, op->arguments.back(), path);
    };
    if (vector_store(*op)) update(op->arguments.front());
    if (const auto lock = guard_owner(f, *op, shapes)) update(*lock);
}

// Ordinary Vec stores still require a local binding. A lock updates
// the shared identity, even for a projection or a returned handle.
template<class Local, class Shared>
void store_views(const TirFunction& f, const TirValue& value, Shapes& shapes,
                 const std::vector<Summary>& summaries, Local local, Shared shared) {
    view_stores(f, value, shapes, summaries,
        [&](ValueId target, const Path& owner, const Path& field, ValueId source, const Path& path) {
            const auto& object = f.values[target.value];
            if (!owner.empty() || shapes.types.is_lock(object.type))
                return shared(target, owner, field, source, path);
            const auto* read = std::get_if<TirRead>(&object.kind);
            if (!read)
                throw DiagnosticError(DiagnosticKind::Semantic, "store borrowed views through a local Vec binding", value.span);
            local(read->place.value, field, source, path);
        });
}

struct Liveness { std::vector<Live> incoming; std::vector<std::vector<Live>> after; };
struct AliasFlow {
    bool retain_all_captures{};
    // These operand slots outlive lexical cleanup, matching LLVM retention.
    std::set<std::size_t> pins;
    std::map<Carrier, std::size_t> ids;
    // One synthetic reader per Task site, after all ordinary carriers.
    // It can overlap several leaves without making them aliases of each other.
    std::map<std::size_t, std::size_t> readers;
    // A task may also capture unrelated shared views. Only native paths
    // link to the second marker.
    std::map<std::size_t, std::size_t> exclusive;
    // A read-only binding stays read-only across projections and borrowed
    // call results. A fresh assignment severs the link to this marker.
    std::optional<std::size_t> readonly_box;
    // Follow views of every version protected by the current guard, even
    // after the binding moves on to a different allocation.
    std::optional<std::size_t> protected_storage;
    std::vector<Aliases> incoming;
};
void fresh(Aliases& state, std::size_t destination) {
    const auto old = state[destination];
    for (const auto other : old) state[other].erase(destination);
    state[destination] = {destination};
}
void reference(Aliases& state, std::size_t destination, const std::vector<std::size_t>& sources) {
    std::set<std::size_t> links;
    for (const auto source : sources) merge(links, state[source]);
    fresh(state, destination);
    for (const auto other : links) { state[destination].insert(other); state[other].insert(destination); }
}
std::optional<std::size_t> carrier(const AliasFlow& flow, bool value, std::size_t index, const Path& path) {
    const auto found = flow.ids.find({value, index, path});
    return found == flow.ids.end() ? std::nullopt : std::optional{found->second};
}
void finish_reader(const AliasFlow& flow, Aliases& state, ValueId task) {
    if (const auto found = flow.readers.find(task.value); found != flow.readers.end())
        fresh(state, found->second);
    if (const auto found = flow.exclusive.find(task.value); found != flow.exclusive.end())
        fresh(state, found->second);
}
void transition(const Tir& tir, const TirFunction& function, const TirInstruction& instruction,
                const std::vector<Summary>& summaries, Shapes& shapes, const AliasFlow& flow, Aliases& state) {
    auto source = [&](ValueId id, const Path& path) {
        std::vector<std::size_t> result;
        if (const auto found = carrier(flow, true, id.value, path)) result.push_back(*found);
        return result;
    };
    if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
        const auto* read = std::get_if<TirRead>(&function.values[assign->value.value].kind);
        for (const auto& [path, kind] : shapes.get(function.places[assign->place.value].type)) {
            const auto target = *carrier(flow, false, assign->place.value, path);
            reference(state, target, source(assign->value, path));
            if (read && read->place != assign->place && tir.types.is_box(kind)) {
                state[target].insert(*flow.readonly_box);
                state[*flow.readonly_box].insert(target);
            }
        }
        return;
    }
    const auto* id = std::get_if<ValueId>(&instruction);
    if (!id) return;
    const auto& value = function.values[id->value];
    auto extend = [&](const Carrier& slot, ValueId src, const Path& path) {
        const auto destination = flow.ids.at(slot);
        reference(state, destination, {destination, flow.ids.at({true, src.value, path})});
    };
    store_views(function, value, shapes, summaries,
        [&](auto place, const Path& field, ValueId src, const Path& path) {
            extend({false, place, field}, src, path);
        },
        [&](ValueId target, const Path& owner, const Path& field, ValueId src, const Path& path) {
            const auto handle = flow.ids.at({true, target.value, owner});
            // Update each matching carrier independently. Transitive closure
            // would incorrectly join sibling locks after conditional aliases.
            for (const auto& [slot, index] : flow.ids) {
                if (!state[handle].contains(index)) continue;
                const auto type = slot.value ? function.values[slot.index].type : function.places[slot.index].type;
                if (tir.types.is_lock(shapes.get(type).at(slot.path)))
                    extend({slot.value, slot.index, joined(slot.path, field)}, src, path);
            }
        });
    if (const auto* join = std::get_if<TirTaskJoin>(&value.kind)) {
        finish_reader(flow, state, join->task);
        return;
    }
    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
        const auto reader = flow.readers.find(id->value);
        if (reader == flow.readers.end()) return;
        std::vector<std::size_t> inputs, exclusive;
        const auto& summary = summaries.at(task->function.value);
        for (std::size_t i = 0; i < task->arguments.size(); ++i) {
            const auto arg = task->arguments[i].value;
            for (const auto& [path, type] : shapes.get(function.values[arg].type)) {
                const auto slot = flow.ids.at({true, arg, path});
                const bool accessed = summary.accesses.at(i).contains(path);
                const bool view = tir.types.get(type).kind == TypeKind::Slice
                    && !lock_view(shapes, function.values[arg].type, path);
                if (exclusive_capture(tir.types, type) && (accessed || view || tir.types.get(type).kind != TypeKind::Slice))
                    exclusive.push_back(slot);
                if (container_rules::track_view[flow.retain_all_captures][accessed] || tir.types.restricted_vector(type) || view)
                    inputs.push_back(slot);
            }
        }
        reference(state, reader->second, inputs);
        if (!exclusive.empty()) reference(state, flow.exclusive.at(id->value), exclusive);
        return;
    }
    if (std::holds_alternative<TirReceiver>(value.kind)) return; // Initialized together with the call result.
    if (const auto* call = std::get_if<TirCall>(&value.kind)) {
        struct Copy { std::size_t destination; std::vector<std::size_t> sources; };
        std::vector<Copy> copies;
        std::map<Output, std::set<std::size_t>> shared;
        auto output = [&](ValueId destination, bool receiver) {
            for (const auto& [path, kind] : shapes.get(function.values[destination.value].type)) { (void)kind;
                const auto target = *carrier(flow, true, destination.value, path);
                fresh(state, target);
                Copy copy{target, {}};
                const auto found = summaries[call->function.value].outputs.find({receiver, path});
                if (found != summaries[call->function.value].outputs.end()) for (const auto& dependency : found->second) {
                    if (dependency.input) {
                        const auto roots = source(call->arguments[dependency.parameter], dependency.path);
                        copy.sources.insert(copy.sources.end(), roots.begin(), roots.end());
                    } else shared[dependency.fresh].insert(target);
                }
                copies.push_back(std::move(copy));
            }
        };
        output(*id, false);
        for (std::size_t i = 0; i < function.values.size(); ++i)
            if (const auto* result = std::get_if<TirReceiver>(&function.values[i].kind); result && result->call == *id) output(ValueId{static_cast<std::uint32_t>(i)}, true);
        for (const auto& copy : copies) if (!copy.sources.empty()) reference(state, copy.destination, copy.sources);
        for (const auto& [key, group] : shared) { (void)key;
            for (const auto a : group) for (const auto b : group) { state[a].insert(b); state[b].insert(a); }
        }
        return;
    }
    for (const auto& [path, kind] : shapes.get(value.type)) { (void)kind;
        const auto destination = *carrier(flow, true, id->value, path);
        std::vector<std::size_t> roots;
        if (const auto* read = std::get_if<TirRead>(&value.kind)) {
            if (const auto found = carrier(flow, false, read->place.value, path)) roots.push_back(*found);
        } else if (array_operation(value)) {
            for (const auto& [arg, key] : array_sources(tir.types, function, value, path))
                roots.push_back(flow.ids.at({true, arg.value, key}));
        } else if (const auto* slice = std::get_if<TirSlice>(&value.kind)) {
            const auto owner = function.values[slice->object.value].type;
            for (const auto& [key, type] : shapes.get(owner))
                if (key == path || tir.types.is_buffer_array(owner))
                    roots.push_back(flow.ids.at({true, slice->object.value, key}));
        } else if (const auto indexed = indexed_source(value); indexed && native_leaf(tir.types, kind))
            roots = source(*indexed, {});
        else if (const auto owner = view_source(value); owner && tir.types.get(kind).kind == TypeKind::Slice)
            roots = source(*owner, path);
        else if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
                 !flow.retain_all_captures && op && op->builtin == BuiltinId::BoxGet && tir.types.native_vector(kind))
            roots = source(op->arguments.front(), {});
        else if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && op->builtin == BuiltinId::PtrOffset)
            roots = source(op->arguments.front(), {});
        else if (const auto* projection = std::get_if<TirEnumField>(&value.kind))
            roots = source(projection->object, prepend(projection->index, path));
        else if (const auto* variant = std::get_if<TirEnumConstruct>(&value.kind)) {
            const auto offset = tir.types.variant_offset(value.type, variant->variant);
            for (std::size_t i = 0; i < variant->arguments.size(); ++i)
                if (prefix(path, offset + i)) roots = source(variant->arguments[i], Path(path.begin() + 1, path.end()));
        } else if (const auto* projection = std::get_if<TirField>(&value.kind))
            roots = source(projection->object, tir.types.get(function.values[projection->object.value].type).resource ? Path{} : prepend(projection->index, path));
        else if (const auto* update = std::get_if<TirUpdateField>(&value.kind))
            roots = prefix(path, update->index) ? source(update->value, Path(path.begin() + 1, path.end())) : source(update->object, path);
        else if (const auto* construct = std::get_if<TirConstruct>(&value.kind); construct && !tir.types.get(value.type).resource) {
            for (std::size_t i = 0; i < construct->arguments.size(); ++i) if (prefix(path, construct->fields[i])) roots = source(construct->arguments[i], Path(path.begin() + 1, path.end()));
        } else if (const auto* load = std::get_if<TirLoad>(&value.kind)) roots = source(load->pointer, {});
        if (roots.empty()) fresh(state, destination); else reference(state, destination, roots);
        if (flow.protected_storage && tir.types.is_view_storage(value.type)) {
            const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
            if (op && (op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite
                       || op->builtin == BuiltinId::SyncReplace)) {
                state[destination].insert(*flow.protected_storage);
                state[*flow.protected_storage].insert(destination);
            }
        }
    }
}
// End a borrow at its lexical join, including a join on an outgoing edge.
// An ordinary argument temporary may have been dropped much earlier.
void finish_readers(const TirBlock& block, std::size_t position, std::size_t& next,
                    const AliasFlow& flow, Aliases& state) {
    while (next < block.cleanups.size() && block.cleanups[next].before_instruction == position) {
        const auto& cleanup = block.cleanups[next++];
        for (const auto task : cleanup.tasks) finish_reader(flow, state, task);
        if (!flow.retain_all_captures) continue;
        // Dead temporary slots cannot share cleanup responsibility at a
        // later transfer. Preserve independent Task and slice edges.
        auto forget = [&](bool value, std::size_t index) {
            auto it = flow.ids.lower_bound({value, index, {}});
            while (it != flow.ids.end() && it->first.value == value && it->first.index == index)
                fresh(state, (it++)->second);
        };
        for (const auto id : cleanup.values) if (!flow.pins.contains(id.value)) forget(true, id.value);
        for (const auto id : cleanup.places) forget(false, id.value);
    }
}
AliasFlow aliases(const Tir& tir, const TirFunction& function, const std::vector<Summary>& summaries,
                  Shapes& shapes, const std::vector<Aliases>* certificate = nullptr, bool retain_all = false,
                  const std::set<std::size_t>& pins = {}) {
    AliasFlow result;
    result.retain_all_captures = retain_all;
    result.pins = pins;
    for (std::size_t i = 0; i < function.places.size(); ++i)
        for (const auto& [path, kind] : shapes.get(function.places[i].type)) { (void)kind; result.ids.emplace(Carrier{false, i, path}, result.ids.size()); }
    for (std::size_t i = 0; i < function.values.size(); ++i)
        for (const auto& [path, kind] : shapes.get(function.values[i].type)) { (void)kind; result.ids.emplace(Carrier{true, i, path}, result.ids.size()); }
    for (std::size_t i = 0; i < function.values.size(); ++i)
        if (const auto* task = std::get_if<TirTaskCreate>(&function.values[i].kind)) {
            const auto& summary = summaries.at(task->function.value);
            for (std::size_t j = 0; j < task->arguments.size(); ++j)
                for (const auto& path : summary.writes.at(j))
                    if (!tir.types.is_lock(shapes.get(function.values[task->arguments[j].value].type).at(path)))
                        throw DiagnosticError(DiagnosticKind::Semantic, "Task target may mutate a captured resource", function.values[i].span);
            bool managed_rows = false;
            for (auto arg : task->arguments) for (const auto& [path, kind] : shapes.get(function.values[arg.value].type)) {
                managed_rows |= tir.types.restricted_vector(kind) || tir.types.get(kind).kind == TypeKind::Slice;
                if (exclusive_capture(tir.types, kind)) result.exclusive.emplace(i, 0);
            }
            if (retain_all || managed_rows || result.exclusive.contains(i)
                || std::ranges::any_of(summary.accesses, [](const Demand& paths) { return !paths.empty(); }))
                result.readers.emplace(i, result.ids.size() + result.readers.size());
        }
    auto count = result.ids.size() + result.readers.size();
    for (auto& [site, marker] : result.exclusive) marker = count++;
    for (const auto& place : function.places)
        for (const auto& [path, kind] : shapes.get(place.type))
            if (tir.types.is_box(kind)) result.readonly_box = count;
    count += result.readonly_box.has_value();
    if (retain_all) result.protected_storage = count++;
    Aliases empty(count);
    for (std::size_t i = 0; i < empty.size(); ++i) empty[i].insert(i);
    result.incoming.resize(function.blocks.size(), empty);
    std::vector<Aliases> outgoing(function.blocks.size(), empty);
    const auto control = analyze_control_flow(function);
    auto transfer = [&](const TirBlock& block, Aliases& state) {
        std::size_t next = 0;
        for (std::size_t i = 0; i < block.instructions.size(); ++i) {
            finish_readers(block, i, next, result, state);
            transition(tir, function, block.instructions[i], summaries, shapes, result, state);
        }
        finish_readers(block, block.instructions.size(), next, result, state);
    };
    if (certificate) {
        result.incoming = *certificate;
        check(result.incoming.size() == function.blocks.size());
        for (const auto& state : result.incoming) {
            check(state.size() == empty.size() && included(empty, state));
            for (std::size_t i = 0; i < state.size(); ++i)
                for (auto j : state[i]) check(j < state.size() && state[j].contains(i));
        }
        for (auto block : control.order) {
            auto state = result.incoming[block.value];
            transfer(function.blocks[block.value], state);
            for (const auto successor : control.successors[block.value])
                check(included(state, result.incoming[successor.value]));
        }
        return result;
    }
    bool changed;
    do {
        changed = false;
        for (const auto block : control.order) {
            auto state = empty;
            if (block != function.entry) for (const auto previous : control.predecessors[block.value])
                for (std::size_t i = 0; i < state.size(); ++i) merge(state[i], outgoing[previous.value][i]);
            result.incoming[block.value] = state;
            transfer(function.blocks[block.value], state);
            changed |= state != outgoing[block.value]; outgoing[block.value] = std::move(state);
        }
    } while (changed);
    return result;
}

Flow origins(const Tir& tir, const TirFunction& function, const std::vector<Summary>& summaries,
             Shapes& shapes, const Flow* certificate = nullptr) {
    const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
    const State empty{std::vector<Data>(pc), std::vector<Owners>(pc), {}};
    auto entry = empty;
    for (std::size_t i = 0; i < pc; ++i) if (const auto parameter = function.places[i].parameter)
        for (const auto& [path, kind] : shapes.get(function.places[i].type)) {
            entry.values[i][path].insert({true, *parameter, path, {}, kind});
            entry.owners[i][path].insert({i, path});
        }
    Flow result = certificate ? *certificate
        : Flow{std::vector<State>(bc, empty), std::vector<Data>(vc), std::vector<Owners>(vc)};
    std::vector<State> outgoing(bc, empty);
    const auto control = analyze_control_flow(function);
    bool changed = false;
    enum class Mode { Infer, Replay, GroundOwners };
    auto mode = certificate ? Mode::Replay : Mode::Infer;
    auto transfer = [&](BlockId block, State state) {
            auto hydrate = [&](Data& data, TypeId type) {
                if (state.lock_views.empty()) return;
                for (const auto& [path, kind] : shapes.get(type)) if (tir.types.is_lock(kind))
                    for (const auto& root : at(data, path)) {
                        const auto found = state.lock_views.find(root);
                        if (found == state.lock_views.end()) continue;
                        for (const auto& [field, roots] : found->second)
                            merge(data[joined(path, field)], roots);
                    }
            };
            for (const auto& instruction : function.blocks[block.value].instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    state.values[assign->place.value] = result.values[assign->value.value];
                    hydrate(state.values[assign->place.value], function.places[assign->place.value].type);
                    state.owners[assign->place.value] = result.owners[assign->value.value];
                    continue;
                }
                const auto* id = std::get_if<ValueId>(&instruction);
                if (!id) continue;
                const auto& value = function.values[id->value];
                store_views(function, value, shapes, summaries,
                    [&](auto place, const Path& field, ValueId source, const Path& path) {
                        merge(state.values[place][field], at(result.values[source.value], path));
                    },
                    [&](ValueId target, const Path& owner, const Path& field, ValueId source, const Path& path) {
                        for (const auto& root : at(result.values[target.value], owner))
                            merge(state.lock_views[root][field], at(result.values[source.value], path));
                    });
                Data data; Owners owners;
                if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    data = state.values[read->place.value];
                    if (tir.types.get(value.type).kind == TypeKind::Pointer) owners = state.owners[read->place.value];
                    else for (const auto& [path, kind] : shapes.get(value.type)) { (void)kind; owners[path].insert({read->place.value, path}); }
                } else if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && op->builtin == BuiltinId::PtrOffset) {
                    const auto base = op->arguments.front().value;
                    data = result.values[base];
                    owners = result.owners[base];
                } else if (array_operation(value)) {
                    for (const auto& [path, kind] : shapes.get(value.type))
                        for (const auto& [arg, key] : array_sources(tir.types, function, value, path)) {
                            merge(data[path], at(result.values[arg.value], key));
                            merge(owners[path], at(result.owners[arg.value], key));
                        }
                } else if (const auto* view = std::get_if<TirSlice>(&value.kind)) {
                    const auto source = view->object.value;
                    // Keep the storage roots for loan checks, plus a distinct
                    // view site for loop reuse and local escape checks.
                    if (tir.types.is_buffer_array(function.values[source].type)) {
                        for (const auto& [key, roots] : result.values[source]) merge(data[{}], roots);
                    } else data = result.values[source];
                    const auto type = function.values[source].type;
                    // A parameter's external allocation survives the callee.
                    // Inline arrays still refer to a frame-local snapshot.
                    if (tir.types.get(type).kind != TypeKind::Slice
                        && (!tir.types.is_view_storage(type)
                            || std::ranges::any_of(at(data, {}), [](const Origin& root) { return !root.input; })))
                        data[{}].insert({false, id->value, {}, {}, value.type});
                } else if (const auto* projection = std::get_if<TirEnumField>(&value.kind)) {
                    data = field(result.values[projection->object.value], projection->index);
                    owners = field(result.owners[projection->object.value], projection->index);
                } else if (const auto* variant = std::get_if<TirEnumConstruct>(&value.kind)) {
                    const auto offset = tir.types.variant_offset(value.type, variant->variant);
                    for (std::size_t i = 0; i < variant->arguments.size(); ++i) {
                        insert_field(data, result.values[variant->arguments[i].value], offset + i);
                        insert_field(owners, result.owners[variant->arguments[i].value], offset + i);
                    }
                } else if (const auto* projection = std::get_if<TirField>(&value.kind)) {
                    if (tir.types.get(function.values[projection->object.value].type).resource) {
                        if (tir.types.get(value.type).kind == TypeKind::Pointer) { data = result.values[projection->object.value]; owners = result.owners[projection->object.value]; }
                    } else { data = field(result.values[projection->object.value], projection->index); owners = field(result.owners[projection->object.value], projection->index); }
                } else if (const auto* update = std::get_if<TirUpdateField>(&value.kind)) {
                    data = result.values[update->object.value]; owners = result.owners[update->object.value];
                    erase_field(data, update->index); erase_field(owners, update->index);
                    insert_field(data, result.values[update->value.value], update->index); insert_field(owners, result.owners[update->value.value], update->index);
                } else if (const auto* construct = std::get_if<TirConstruct>(&value.kind); construct && !tir.types.get(value.type).resource) {
                    for (std::size_t i = 0; i < construct->arguments.size(); ++i) {
                        insert_field(data, result.values[construct->arguments[i].value], construct->fields[i]);
                        insert_field(owners, result.owners[construct->arguments[i].value], construct->fields[i]);
                    }
                } else {
                    const auto* call = std::get_if<TirCall>(&value.kind);
                    bool receiver = false;
                    ValueId site = *id;
                    if (const auto* returned = std::get_if<TirReceiver>(&value.kind)) {
                        call = std::get_if<TirCall>(&function.values[returned->call.value].kind);
                        receiver = true; site = returned->call;
                    }
                    if (call) {
                        const auto& summary = summaries.at(call->function.value);
                        for (const auto& [path, kind] : shapes.get(value.type))
                            if (const auto found = summary.outputs.find({receiver, path}); found != summary.outputs.end())
                                for (const auto& dependency : found->second) {
                                    if (dependency.input) {
                                        const auto argument = call->arguments.at(dependency.parameter).value;
                                        merge(data[path], at(result.values[argument], dependency.path));
                                        merge(owners[path], at(result.owners[argument], dependency.path));
                                    } else data[path].insert({false, site.value, {}, dependency.fresh, kind});
                                }
                    } else if (const auto* load = std::get_if<TirLoad>(&value.kind); load && tir.types.get(value.type).kind == TypeKind::Pointer) {
                        data = result.values[load->pointer.value]; owners = result.owners[load->pointer.value];
                    } else {
                        const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
                        for (const auto& [path, kind] : shapes.get(value.type)) {
                            if (tir.types.get(kind).kind == TypeKind::Slice) {
                                if (op && op->builtin == BuiltinId::VecCreate) continue;
                                if (const auto owner = view_source(value)) {
                                    data[path] = at(result.values[owner->value], path);
                                    continue;
                                }
                            }
                            data[path].insert({false, id->value, {}, {false, path}, kind});
                        }
                    }
                }
                hydrate(data, value.type);
                if (mode == Mode::Replay) {
                    check(included(data, result.values[id->value]) && included(owners, result.owners[id->value])
                        && included(result.owners[id->value], owners));
                } else {
                    if (mode == Mode::Infer) changed |= merge(result.values[id->value], data);
                    changed |= merge(result.owners[id->value], owners);
                }
            }
            for (std::size_t i = 0; i < pc; ++i) hydrate(state.values[i], function.places[i].type);
            return state;
    };
    auto solve = [&] {
        do {
            changed = false;
            for (const auto block : control.order) {
                auto state = block == function.entry ? entry : empty;
                if (block != function.entry) for (const auto predecessor : control.predecessors[block.value]) {
                    for (const auto& [root, views] : outgoing[predecessor.value].lock_views)
                        merge(state.lock_views[root], views);
                    for (std::size_t i = 0; i < pc; ++i) {
                        merge(state.values[i], outgoing[predecessor.value].values[i]);
                        merge(state.owners[i], outgoing[predecessor.value].owners[i]);
                    }
                }
                result.incoming[block.value] = state;
                state = transfer(block, std::move(state));
                changed |= state != outgoing[block.value];
                outgoing[block.value] = std::move(state);
            }
        } while (changed);
    };
    if (certificate) {
        check(result.incoming.size() == bc && result.values.size() == vc && result.owners.size() == vc);
        for (const auto& state : result.incoming) check(state.values.size() == pc && state.owners.size() == pc);
        check(included(entry, result.incoming[function.entry.value]));
        for (const auto block : control.order) {
            const auto state = transfer(block, result.incoming[block.value]);
            for (const auto successor : control.successors[block.value])
                check(included(state, result.incoming[successor.value]));
        }
        // A singleton owner exempts the access's own carrier from conflict
        // checking. A cyclic, self-supporting owner claim is not sufficient.
        // Ground only these owner candidates from entry/read seeds, using the
        // checked call summaries. Origin sets, alias and liveness fixed points
        // are not recomputed.
        auto supplied = std::move(result);
        result = Flow{std::vector<State>(bc, empty), std::vector<Data>(vc), std::vector<Owners>(vc)};
        mode = Mode::GroundOwners;
        solve();
        check(included(result.owners, supplied.owners) && included(supplied.owners, result.owners));
        for (std::size_t i = 0; i < bc; ++i)
            check(included(result.incoming[i].owners, supplied.incoming[i].owners)
                && included(supplied.incoming[i].owners, result.incoming[i].owners));
        return supplied;
    }
    solve();
    return result;
}

using Targets = std::vector<std::pair<ValueId, Path>>;
Targets writes(const TirFunction& function, const TirValue& value, const std::vector<Summary>& summaries) {
    Targets result;
    if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind); call &&
        (writes_storage(call->builtin) || call->builtin == BuiltinId::MemCopy || call->builtin == BuiltinId::MemFill
            || call->builtin == BuiltinId::AllocDeallocate))
        result.push_back({call->arguments.at(0), {}});
    if (const auto* call = std::get_if<TirCall>(&value.kind))
        for (std::size_t i = 0; i < call->arguments.size(); ++i)
            for (const auto& path : summaries.at(call->function.value).writes[i]) result.push_back({call->arguments[i], path});
    (void)function;
    return result;
}

Liveness liveness(const Tir& tir, const TirFunction& function, const std::vector<Summary>& summaries,
                  Shapes& shapes, const std::vector<Live>* certificate = nullptr, bool transferring = false) {
    const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
    const Live empty{std::vector<Demand>(pc), std::vector<Demand>(vc)};
    Liveness result{std::vector<Live>(bc, empty), std::vector<std::vector<Live>>(bc)};
    std::vector<Live> outgoing(bc, empty);
    const auto control = analyze_control_flow(function);
    auto backwards = [&](BlockId block, Live live, bool record) {
        const auto& source = function.blocks[block.value];
        auto all = [&](ValueId id) { for (const auto& [path, kind] : shapes.get(function.values[id.value].type)) { (void)kind; live.values[id.value].insert(path); } };
        if (const auto* returned = std::get_if<TirReturn>(&source.terminator)) {
            if (returned->value) all(*returned->value);
            if (returned->receiver) all(*returned->receiver);
        }
        if (record) result.after[block.value].resize(source.instructions.size());
        for (std::size_t i = source.instructions.size(); i-- > 0;) {
            if (record) result.after[block.value][i] = live;
            const auto& instruction = source.instructions[i];
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (transferring) all(assign->value);
                else merge(live.values[assign->value.value], live.places[assign->place.value]);
                live.places[assign->place.value].clear();
                continue;
            }
            if (const auto* store = std::get_if<TirStore>(&instruction)) { all(store->pointer); all(store->value); continue; }
            const auto id = std::get<ValueId>(instruction);
            const auto& value = function.values[id.value];
            auto needed = std::move(live.values[id.value]); live.values[id.value].clear();
            if (transferring) {
                // Even a read that only copies a handle to an otherwise unused
                // slot would reintroduce cleanup responsibility after a move.
                // A field projection only needs that subtree. Other fields
                // can still be used after moving one of their siblings.
                if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    // A later whole-record load would also recreate native
                    // drop obligations, even for a scalar projection.
                    if (tir.types.has_native(value.type))
                        for (const auto& [path, kind] : shapes.get(value.type))
                            if (tir.types.get(kind).resource) needed.insert(path);
                    merge(live.places[read->place.value], needed);
                } else if (const auto* field = std::get_if<TirField>(&value.kind)) {
                    for (const auto& [path, type] : shapes.get(value.type)) {
                        (void)type;
                        live.values[field->object.value].insert(prepend(field->index, path));
                    }
                } else analysis_detail::reads(value.kind,
                    [&](ValueId operand) { all(operand); return true; }, [](PlaceId) { return true; });
                continue;
            }
            if (const auto* read = std::get_if<TirRead>(&value.kind)) merge(live.places[read->place.value], needed);
            else if (array_operation(value)) {
                for (const auto& path : needed)
                    for (const auto& [arg, key] : array_sources(tir.types, function, value, path))
                        live.values[arg.value].insert(key);
            } else if (const auto* view = std::get_if<TirSlice>(&value.kind)) all(view->object);
            else if (const auto* index = std::get_if<TirSliceIndex>(&value.kind)) all(index->object);
            else if (const auto* projection = std::get_if<TirEnumField>(&value.kind)) {
                for (const auto& path : needed) live.values[projection->object.value].insert(prepend(projection->index, path));
            } else if (const auto* variant = std::get_if<TirEnumConstruct>(&value.kind)) {
                const auto offset = tir.types.variant_offset(value.type, variant->variant);
                for (std::size_t j = 0; j < variant->arguments.size(); ++j)
                    for (const auto& path : needed) if (prefix(path, offset + j))
                        live.values[variant->arguments[j].value].insert(Path(path.begin() + 1, path.end()));
            } else if (const auto* projection = std::get_if<TirField>(&value.kind)) {
                if (tir.types.get(function.values[projection->object.value].type).resource) live.values[projection->object.value].insert(Path{});
                else for (const auto& path : needed) live.values[projection->object.value].insert(prepend(projection->index, path));
            } else if (const auto* update = std::get_if<TirUpdateField>(&value.kind)) {
                for (const auto& path : needed) {
                    if (prefix(path, update->index)) live.values[update->value.value].insert(Path(path.begin() + 1, path.end()));
                    else live.values[update->object.value].insert(path);
                }
            } else if (const auto* construct = std::get_if<TirConstruct>(&value.kind); construct && !tir.types.get(value.type).resource) {
                for (std::size_t j = 0; j < construct->arguments.size(); ++j)
                    for (const auto& path : needed) if (prefix(path, construct->fields[j])) live.values[construct->arguments[j].value].insert(Path(path.begin() + 1, path.end()));
            } else if (const auto* builtin = std::get_if<TirBuiltinCall>(&value.kind)) {
                if (builtin->builtin == BuiltinId::SyncUnlock) all(builtin->arguments.at(0));
                else for (const auto argument : builtin->arguments) all(argument);
            } else if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
                // Propagate the child's demand back to the parent's callers.
                // Distinct formal parameters can alias at a call site.
                const auto& summary = summaries.at(task->function.value);
                for (std::size_t j = 0; j < task->arguments.size(); ++j) {
                    const auto arg = task->arguments[j].value;
                    merge(live.values[arg], summary.accesses.at(j));
                    for (const auto& [path, kind] : shapes.get(function.values[arg].type))
                        if (tir.types.restricted_vector(kind) || (tir.types.get(kind).kind == TypeKind::Slice
                            && !lock_view(shapes, function.values[arg].type, path)))
                            live.values[arg].insert(path);
                }
            } else if (const auto* load = std::get_if<TirLoad>(&value.kind)) all(load->pointer);
            else {
                const auto* call = std::get_if<TirCall>(&value.kind);
                bool receiver = false;
                if (const auto* returned = std::get_if<TirReceiver>(&value.kind)) { call = std::get_if<TirCall>(&function.values[returned->call.value].kind); receiver = true; }
                if (call) {
                    const auto& summary = summaries.at(call->function.value);
                    if (!receiver) for (std::size_t j = 0; j < call->arguments.size(); ++j) merge(live.values[call->arguments[j].value], summary.accesses[j]);
                    for (const auto& path : needed) if (const auto found = summary.outputs.find({receiver, path}); found != summary.outputs.end())
                        for (const auto& dependency : found->second) if (dependency.input) live.values[call->arguments.at(dependency.parameter).value].insert(dependency.path);
                }
            }
        }
        return live;
    };
    if (certificate) {
        result.incoming = *certificate;
        check(result.incoming.size() == bc);
        for (const auto& live : result.incoming) check(live.places.size() == pc && live.values.size() == vc);
        for (const auto block : control.order) {
            auto live = empty;
            for (const auto successor : control.successors[block.value]) {
                for (std::size_t i = 0; i < pc; ++i) merge(live.places[i], result.incoming[successor.value].places[i]);
                for (std::size_t i = 0; i < vc; ++i) merge(live.values[i], result.incoming[successor.value].values[i]);
            }
            check(included(backwards(block, std::move(live), true), result.incoming[block.value]));
        }
        return result;
    }
    bool changed;
    do {
        changed = false;
        for (auto it = control.order.rbegin(); it != control.order.rend(); ++it) {
            auto live = empty;
            for (const auto successor : control.successors[it->value]) {
                for (std::size_t i = 0; i < pc; ++i) merge(live.places[i], result.incoming[successor.value].places[i]);
                for (std::size_t i = 0; i < vc; ++i) merge(live.values[i], result.incoming[successor.value].values[i]);
            }
            outgoing[it->value] = live;
            live = backwards(*it, std::move(live), false);
            changed |= live != result.incoming[it->value]; result.incoming[it->value] = std::move(live);
        }
    } while (changed);
    for (const auto block : control.order) (void)backwards(block, outgoing[block.value], true);
    return result;
}

std::map<Output, Origins> returned(const TirFunction& function, const Flow& flow) {
    std::map<Output, Origins> result;
    for (const auto block : analyze_control_flow(function).order)
        if (const auto* value = std::get_if<TirReturn>(&function.blocks[block.value].terminator)) {
            if (value->value) for (const auto& [path, roots] : flow.values[value->value->value]) merge(result[{false, path}], roots);
            if (value->receiver) for (const auto& [path, roots] : flow.values[value->receiver->value]) merge(result[{true, path}], roots);
        }
    return result;
}
bool mutable_origin(const Tir& tir, const Origin& origin) { return tir.types.has_mutable_resource(origin.kind); }

bool add_outputs(Summary& summary, const TirFunction& function, const Flow& flow) {
    const auto outputs = returned(function, flow);
    // A finite output label preserves aliases between different returned
    // fields and the updated receiver, including recursive calls.
    std::map<Origin, Output> fresh;
    for (const auto& [output, roots] : outputs)
        for (const auto& root : roots) if (!root.input) fresh.try_emplace(root, output);
    bool changed = false;
    for (const auto& [output, roots] : outputs) for (const auto& root : roots)
        changed |= summary.outputs[output].insert(root.input
            ? Dependency{true, root.index, root.path, {}}
            : Dependency{false, 0, {}, fresh.at(root)}).second;
    return changed;
}
// A callee may see distinct parameters that alias at its caller. Preserve
// only the pairs that actually overlap a Task lifetime, including early
// exits, rather than requiring all read and written locks to be distinct.
using Pending = std::set<ValueId>;
std::map<ValueId, Pending> pending_tasks(const TirFunction& f) {
    std::map<ValueId, Pending> result;
    if (std::ranges::none_of(f.values, [](const auto& v) { return std::holds_alternative<TirTaskCreate>(v.kind); }))
        return result;
    const auto cfg = analyze_control_flow(f);
    std::vector<Pending> out(f.blocks.size());
    bool changed;
    do {
        changed = false;
        for (auto b : cfg.order) {
            const auto& block = f.blocks[b.value];
            Pending active;
            for (auto pred : cfg.predecessors[b.value]) merge(active, out[pred.value]);
            std::size_t next = 0;
            for (std::size_t i = 0; i <= block.instructions.size(); ++i) {
                while (next < block.cleanups.size() && block.cleanups[next].before_instruction == i)
                    for (auto task : block.cleanups[next++].tasks) active.erase(task);
                if (i == block.instructions.size()) break;
                const auto* site = std::get_if<ValueId>(&block.instructions[i]);
                if (!site) continue;
                const auto& kind = f.values[site->value].kind;
                if (!active.empty()) result[*site] = active;
                if (const auto* join = std::get_if<TirTaskJoin>(&kind)) active.erase(join->task);
                if (std::holds_alternative<TirTaskCreate>(kind)) active.insert(*site);
            }
            changed |= merge(out[b.value], active);
        }
    } while (changed);
    return result;
}

template<class Visit>
void call_conflicts(const TirValue& value, const std::vector<Summary>& summaries, Visit visit) {
    auto apply = [&](const auto& call) {
        for (const auto& [w, r] : summaries.at(call.function.value).lock_conflicts)
            visit(call.arguments.at(w.place), w.path, call.arguments.at(r.place), r.path);
    };
    if (const auto* call = std::get_if<TirCall>(&value.kind)) apply(*call);
    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) apply(*task);
}

bool add_writes(Shapes& shapes, Summary& summary, const TirFunction& function, const Flow& flow, const std::vector<Summary>& summaries) {
    bool changed = false;
    const auto pending = pending_tasks(function);
    auto separate = [&](ValueId target, const Path& path, ValueId reader, const Path& field) {
        for (const auto& w : at(flow.values[target.value], path)) if (w.input)
            for (const auto& r : at(flow.values[reader.value], field)) if (r.input)
                changed |= summary.lock_conflicts.insert(LockConflict{{w.index, w.path}, {r.index, r.path}}).second;
    };
    // Compose capacity/initialized-prefix effects through field projections,
    // aliases and wrapper calls, independently of the callee's local names.
    auto change = [&](ValueId target, const Path& path, StorageEffect effect) {
        for (const auto& root : at(flow.values[target.value], path))
            if (root.input && shapes.types.is_vec(root.kind))
                changed |= summary.storage_changes.insert({{root.index, root.path}, effect}).second;
    };
    // Indexed loans have a fresh descriptor in this frame. Follow the
    // backing vector to its actual parameter so callers cannot supply the
    // same owner through a second parameter during an exclusive capture.
    std::set<std::pair<ValueId, Path>> visited;
    auto write = [&](auto&& self, ValueId value, const Path& path) -> void {
        if (!visited.emplace(value, path).second) return;
        for (const auto& root : at(flow.values[value.value], path)) {
            if (root.input) changed |= summary.writes.at(root.index).insert(root.path).second;
            else if (native_leaf(shapes.types, root.kind))
                if (const auto source = indexed_source(function.values[root.index]))
                    self(self, *source, {});
        }
    };
    for (const auto block : analyze_control_flow(function).order)
        for (const auto& instruction : function.blocks[block.value].instructions) {
            if (const auto* store = std::get_if<TirStore>(&instruction)) write(write, store->pointer, {});
            else if (const auto* id = std::get_if<ValueId>(&instruction)) {
                const auto& op = function.values[id->value];
                for (const auto& [value, path] : writes(function, op, summaries)) write(write, value, path);
                if (const auto* call = std::get_if<TirCall>(&op.kind)) {
                    for (const auto& [input, effect] : summaries.at(call->function.value).storage_changes)
                        change(call->arguments.at(input.place), input.path, effect);
                } else if (const auto* builtin = std::get_if<TirBuiltinCall>(&op.kind)) {
                    auto apply = [&](StorageEffect effect) { change(builtin->arguments.at(0), {}, effect); };
                    switch (builtin->builtin) {
                    case BuiltinId::StorageReallocate: apply(StorageEffect::Reallocate); break;
                    case BuiltinId::StorageRelease: apply(StorageEffect::Release); break;
                    case BuiltinId::VecAppend: apply(StorageEffect::Reallocate); [[fallthrough]];
                    case BuiltinId::StorageInitialize: apply(StorageEffect::Initialize); break;
                    case BuiltinId::VecWrite: apply(StorageEffect::Replace); break;
                    case BuiltinId::VecPop: apply(StorageEffect::Take); break;
                    default: break;
                    }
                }
                call_conflicts(op, summaries, separate);
                // Compose effects with the reaching origins at this site, not
                // the bindings at return (either argument can be rebound).
                view_stores(function, op, shapes, summaries,
                    [&](ValueId target, const Path& owner, const Path& field, ValueId source, const Path& path) {
                        if (owner.empty() && !shapes.types.is_lock(function.values[target.value].type)) return;
                        if (const auto active = pending.find(*id); active != pending.end())
                            for (auto site : active->second) {
                                const auto& task = std::get<TirTaskCreate>(function.values[site.value].kind);
                                const auto& reads = summaries[task.function.value].accesses;
                                for (std::size_t j = 0; j < task.arguments.size(); ++j) {
                                    const auto arg = task.arguments[j];
                                    const auto& leaves = shapes.get(function.values[arg.value].type);
                                    for (const auto& key : reads[j]) if (shapes.types.is_lock(leaves.at(key)))
                                        separate(target, owner, arg, key);
                                }
                            }
                        for (const auto& lock : at(flow.values[target.value], owner)) {
                            if (!lock.input) continue;
                            for (const auto& root : at(flow.values[source.value], path)) {
                                const bool slice = shapes.types.get(root.kind).kind == TypeKind::Slice;
                                if (!container_rules::escapes[root.input][slice])
                                    throw DiagnosticError(DiagnosticKind::Semantic,
                                        "cannot store a local view into a caller-owned lock; pass a Slice from the caller", op.span);
                                changed |= summary.lock_borrows.insert({lock.index, field, root.index, root.path, lock.path}).second;
                                changed |= summary.writes.at(lock.index).insert(lock.path).second;
                            }
                        }
                    });
                // At the call boundary an exclusive loan requires as much
                // separation as a write, even for a read-only worker.
                if (const auto* task = std::get_if<TirTaskCreate>(&op.kind))
                    for (auto arg : task->arguments)
                        for (const auto& [path, kind] : shapes.get(function.values[arg.value].type))
                            if (exclusive_capture(shapes.types, kind)) write(write, arg, path);
            }
        }
    return changed;
}
bool add_accesses(Summary& summary, const TirFunction& function, const Liveness& live) {
    bool changed = false;
    for (std::size_t i = 0; i < function.places.size(); ++i) if (const auto parameter = function.places[i].parameter)
        changed |= merge(summary.accesses.at(*parameter), live.incoming[function.entry.value].places[i]);
    return changed;
}
Summary empty_summary(const TirFunction& function) {
    Summary result;
    result.accesses.resize(function.parameters.size());
    result.writes.resize(function.parameters.size());
    return result;
}
bool active_function(const TirFunction& function, Shapes& shapes) {
    if (function.foreign) return false;
    if (!shapes.get(function.return_type).empty()) return true;
    for (const auto parameter : function.parameters) if (!shapes.get(parameter).empty()) return true;
    for (const auto& value : function.values) if (!shapes.get(value.type).empty()) return true;
    return false;
}
Summary external_summary(const Tir& tir, const TirFunction& function) {
    auto summary = empty_summary(function);
    if (!function.foreign) return summary;
    for (std::size_t i = 0; i < function.parameters.size(); ++i) if (tir.types.get(function.parameters[i]).kind == TypeKind::Pointer) {
        const auto contract = function.foreign_contracts.empty() ? ForeignParameterContract{} : function.foreign_contracts.at(i);
        summary.accesses[i].insert(Path{});
        if (contract.access != ForeignAccess::Read) summary.writes[i].insert(Path{});
        if (!contract.noescape && tir.types.get(function.return_type).kind == TypeKind::Pointer)
            summary.outputs[{false, {}}].insert({true, i, {}, {}});
    }
    if (tir.types.get(function.return_type).kind == TypeKind::Pointer)
        summary.outputs[{false, {}}].insert({false, 0, {}, {false, {}}});
    return summary;
}
void validate_summary(const TirFunction& function, const Summary& summary, Shapes& shapes) {
    check(summary.accesses.size() == function.parameters.size() && summary.writes.size() == function.parameters.size());
    for (std::size_t i = 0; i < function.parameters.size(); ++i) {
        const auto& leaves = shapes.get(function.parameters[i]);
        for (const auto& path : summary.accesses[i]) check(leaves.contains(path));
        for (const auto& path : summary.writes[i]) check(leaves.contains(path));
    }
    for (const auto& [input, effect] : summary.storage_changes) {
        check(input.place < function.parameters.size() && summary.writes[input.place].contains(input.path));
        check(shapes.types.is_vec(shapes.get(function.parameters[input.place]).at(input.path))
            && effect >= StorageEffect::Reallocate && effect <= StorageEffect::Release);
    }
    for (const auto& [writer, reader] : summary.lock_conflicts) {
        for (const auto& location : {writer, reader}) {
            check(location.place < function.parameters.size());
            const auto& leaves = shapes.get(function.parameters[location.place]);
            check(leaves.contains(location.path) && shapes.types.is_lock(leaves.at(location.path)));
        }
    }
    for (const auto& loan : summary.lock_borrows) {
        check(loan.lock < function.parameters.size() && loan.source < function.parameters.size());
        const auto& parameter = shapes.get(function.parameters[loan.lock]);
        check(parameter.contains(loan.lock_path));
        const auto lock = parameter.at(loan.lock_path);
        const auto& fields = shapes.get(lock);
        const auto& sources = shapes.get(function.parameters[loan.source]);
        check(shapes.types.is_lock(lock) && !loan.field.empty() && fields.contains(loan.field)
            && sources.contains(loan.path) && fields.at(loan.field) == sources.at(loan.path)
            && shapes.types.get(fields.at(loan.field)).kind == TypeKind::Slice
            && summary.writes[loan.lock].contains(loan.lock_path));
    }
    auto output_valid = [&](const Output& output) {
        if (output.receiver && (!function.mutates_receiver || function.parameters.empty())) return false;
        return shapes.get(output.receiver ? function.parameters.front() : function.return_type).contains(output.path);
    };
    for (const auto& [output, deps] : summary.outputs) {
        check(output_valid(output));
        for (const auto& dep : deps) {
            if (dep.input)
                check(dep.parameter < function.parameters.size() && shapes.get(function.parameters[dep.parameter]).contains(dep.path));
            else check(output_valid(dep.fresh));
        }
    }
}
void validate_origins(const Tir& tir, const TirFunction& function, const Flow& flow, Shapes& shapes) {
    const auto pc = function.places.size(), vc = function.values.size();
    check(flow.values.size() == vc && flow.owners.size() == vc && flow.incoming.size() == function.blocks.size());
    auto validate = [&](const Data& data, const Owners& owners) {
        for (const auto& [path, roots] : data) { (void)path;
            for (const auto& root : roots) {
                check(root.kind.value < tir.types.size());
                if (root.input)
                    check(root.index < function.parameters.size()
                        && shapes.get(function.parameters[root.index]).contains(root.path)
                        && shapes.get(function.parameters[root.index]).at(root.path) == root.kind);
                else {
                    check(root.index < vc && root.path.empty());
                    const auto& producer = function.values[root.index];
                    auto type = producer.type;
                    if (root.fresh.receiver) {
                        const auto* call = std::get_if<TirCall>(&producer.kind);
                        check(call && call->function.value < tir.functions.size());
                        const auto& target = tir.functions[call->function.value];
                        check(target.mutates_receiver && !target.parameters.empty());
                        type = target.parameters.front();
                    }
                    check(shapes.get(type).contains(root.fresh.path));
                }
            }
        }
        for (const auto& [path, locations] : owners) { (void)path;
            for (const auto& location : locations)
                check(location.place < pc && shapes.get(function.places[location.place].type).contains(location.path));
        }
    };
    for (std::size_t i = 0; i < vc; ++i) validate(flow.values[i], flow.owners[i]);
    for (const auto& state : flow.incoming) {
        check(state.values.size() == pc && state.owners.size() == pc);
        for (std::size_t i = 0; i < pc; ++i) validate(state.values[i], state.owners[i]);
        for (const auto& [lock, views] : state.lock_views) {
            validate(Data{{{}, {lock}}}, {});
            check(tir.types.is_lock(lock.kind));
            const auto& fields = shapes.get(lock.kind);
            for (const auto& [path, roots] : views)
                check(!path.empty() && fields.contains(path) && tir.types.get(fields.at(path)).kind == TypeKind::Slice);
            validate(views, {});
        }
    }
}

// The lock becomes the only owner. At unlock the temporary carriers
// of the borrow must likewise relinquish responsibility before unblocking
// another thread. Neither operation allocates, copies or destroys the payload.
LockTransfers lock_transfers(const Tir& tir, const TirFunction& function, const Flow& flow,
                             const std::vector<Summary>& summaries, Shapes& shapes,
                             const std::set<std::size_t>& pins) {
    const auto& values = function.values;
    auto payload = [&](const TirValue& value) -> std::optional<ValueId> {
        const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
        if (!op || (op->builtin != BuiltinId::SyncCreate && op->builtin != BuiltinId::SyncReplace
                    && op->builtin != BuiltinId::SyncUnlock))
            return {};
        if (op->builtin == BuiltinId::SyncUnlock && op->arguments.size() != 2) return {};
        const auto id = op->arguments.back();
        return tir.types.is_storage(values.at(id.value).type) ? std::optional{id} : std::nullopt;
    };
    if (std::ranges::none_of(values, [&](const auto& v) { return payload(v).has_value(); })) return {};
    // A Task frame retains even arguments the worker never reads. Ordinary
    // write permissions only need the worker's read set, so keep these facts
    // local to ownership transfer.
    const auto alias = aliases(tir, function, summaries, shapes, nullptr, true, pins);
    const auto live = liveness(tir, function, summaries, shapes, nullptr, true);
    LockTransfers transfers;
    for (const auto block : analyze_control_flow(function).order) {
        auto relations = alias.incoming[block.value];
        const auto& source = function.blocks[block.value];
        std::size_t next = 0;
        for (std::size_t i = 0; i < source.instructions.size(); ++i) {
            finish_readers(source, i, next, alias, relations);
            const auto& instruction = source.instructions[i];
            if (const auto* id = std::get_if<ValueId>(&instruction)) {
                const auto& value = values[id->value];
                if (const auto arg = payload(value)) {
                    const Path root_path;
                    const auto& roots = at(flow.values[arg->value], root_path);
                    if (roots.empty() || std::ranges::any_of(roots, [](const Origin& root) { return root.input; }))
                        throw DiagnosticError(DiagnosticKind::Semantic, "cannot transfer a borrowed parameter into a lock", value.span);
                    const auto& links = relations.at(alias.ids.at({true, arg->value, {}}));
                    const auto reader = links.lower_bound(alias.ids.size());
                    if (reader != links.end() && *reader < alias.ids.size() + alias.readers.size())
                        throw DiagnosticError(DiagnosticKind::Semantic, "lock transfer conflicts with a live Task capture", value.span);
                    const auto& after = live.after[block.value][i];
                    const bool unlock = std::get<TirBuiltinCall>(value.kind).builtin == BuiltinId::SyncUnlock;
                    auto& moved = transfers[id->value];
                    for (const auto& [slot, index] : alias.ids) {
                        const bool guarded = unlock && relations[index].contains(*alias.protected_storage);
                        if (!links.contains(index) && !guarded) continue;
                        const auto& demand = slot.value ? after.values : after.places;
                        const bool needed = demand[slot.index].contains(slot.path);
                        const auto type = slot.value ? values[slot.index].type : function.places[slot.index].type;
                        const auto leaf = shapes.get(type).at(slot.path);
                        const bool escapes = !container_rules::guard_exit[guarded][needed];
                        if (escapes && native_leaf(tir.types, leaf))
                            throw DiagnosticError(DiagnosticKind::Semantic,
                                "borrowed native resource cannot escape its with block", value.span);
                        if (escapes && tir.types.get(leaf).kind == TypeKind::Slice)
                            throw DiagnosticError(DiagnosticKind::Semantic,
                                "cannot return a Slice of a protected Vec or Buffer or let it escape its with block", value.span);
                        if (!links.contains(index)) continue;
                        if (needed)
                            throw DiagnosticError(DiagnosticKind::Semantic,
                                "lock transfer conflicts with a live reference to the protected resource", value.span);
                        // A dead slice holds no release responsibility.
                        if (shapes.get(type).at(slot.path) == values[arg->value].type) moved.push_back(slot);
                    }
                    check(!moved.empty());
                }
            }
            transition(tir, function, instruction, summaries, shapes, alias, relations);
        }
    }
    return transfers;
}

// The same certificate describes disjoint Box and native row transfers.
// A Box owns a disjoint tree. Loading the payload borrows its leaves unless
// the result escapes through a return. Such a load must consume a local owner.
// The same transfer check admits creation from a last-use payload.
// A descriptor passed by value may be the last carrier of a returned
// view's allocation. Keep that exact argument version, including temporaries.
// Forwarded Slice arguments already have a backing in their own caller.
using ViewPins = std::map<std::size_t, Demand>;
ViewPins view_pins(const TirFunction& f, const std::vector<Summary>& summaries, Shapes& shapes) {
    ViewPins pins;
    for (const auto& value : f.values) {
        const auto* call = std::get_if<TirCall>(&value.kind);
        if (!call) continue;
        for (const auto& [output, deps] : summaries.at(call->function.value).outputs) {
            const auto type = output.receiver ? f.values.at(call->arguments.at(0).value).type : value.type;
            if (shapes.types.get(shapes.get(type).at(output.path)).kind != TypeKind::Slice) continue;
            for (const auto& dep : deps) if (dep.input) {
                const auto arg = call->arguments.at(dep.parameter).value;
                const auto source = shapes.get(f.values[arg].type).at(dep.path);
                if (shapes.types.is_view_storage(source)) pins[arg].insert(dep.path);
            }
        }
    }
    return pins;
}

// An argument slot can be populated again on a loop back edge. The old
// version must no longer support a demanded view or an unjoined Task.
void check_view_reuse(const TirFunction& f, Shapes& shapes, const AliasFlow& alias, const Aliases& state,
                      const Live& after, ValueId id, const Demand& paths) {
    for (const auto& path : paths) {
        const auto& links = state.at(alias.ids.at({true, id.value, path}));
        for (const auto& [task, marker] : alias.readers)
            if (links.contains(marker)) throw DiagnosticError(DiagnosticKind::Semantic,
                "Slice backing would be overwritten while a Task is still reading it", f.values[id.value].span);
        for (const auto& [slot, index] : alias.ids) {
            if (!links.contains(index) || !(slot.value ? after.values : after.places)[slot.index].contains(slot.path)) continue;
            const auto type = slot.value ? f.values[slot.index].type : f.places[slot.index].type;
            if (shapes.types.get(shapes.get(type).at(slot.path)).kind == TypeKind::Slice)
                throw DiagnosticError(DiagnosticKind::Semantic,
                    "Slice backing would be overwritten by a later loop iteration while an earlier view is still live", f.values[id.value].span);
        }
    }
}

BoxPlan box_plan(const Tir& tir, const TirFunction& f, const Flow& flow,
                 const std::vector<Summary>& summaries, Shapes& shapes, const ViewPins& views) {
    const auto& types = tir.types;
    const auto& values = f.values;
    BoxPlan plan;
    for (const auto& [id, paths] : views) plan.pins.insert(id);
    auto operation = [&](std::size_t i, BuiltinId op) {
        const auto* call = std::get_if<TirBuiltinCall>(&values[i].kind);
        return call && call->builtin == op && types.is_resource(values[call->arguments.at(0).value].type)
            && (op == BuiltinId::BoxCreate || types.is_resource(values[i].type));
    };
    // An external handle has no clone operation. Its vector slot owns it
    // until pop, replacement or drop. Only an indexed read creates a loan.
    std::set<std::size_t> loads, takes, row_reads, row_stores;
    bool creates = false;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (operation(i, BuiltinId::BoxGet)) loads.insert(i);
        creates |= operation(i, BuiltinId::BoxCreate);
        if (indexed_source(values[i]) && (types.has_native(values[i].type) || types.native_vector(values[i].type))) {
            loads.insert(i);
            row_reads.insert(i);
        }
        if (const auto* op = std::get_if<TirBuiltinCall>(&values[i].kind); op && vector_store(*op)) {
            const auto row = values[op->arguments.back().value].type;
            if (types.has_native(row) || types.native_vector(row)) row_stores.insert(i);
        }
    }
    if (!creates && loads.empty() && row_stores.empty()) return plan;
    auto argument = [&](std::size_t i) {
        if (const auto source = indexed_source(values[i])) return *source;
        return std::get<TirBuiltinCall>(values[i].kind).arguments.front();
    };
    auto reject = [&](std::size_t i, const char* message) {
        throw DiagnosticError(DiagnosticKind::Semantic, message, values[i].span);
    };
    // Propagate escape requirements back through nested dereferences. Each
    // intermediate owner must independently pass the last-use check below.
    std::vector<std::size_t> work;
    auto require_owner = [&](const Origins& roots) {
        for (const auto& root : roots)
            if (!root.input && loads.contains(root.index)) {
                if (row_reads.contains(root.index)) {
                    if (native_leaf(types, root.kind))
                        reject(root.index, "cannot return a borrowed Vec resource; use pop() to take ownership");
                } else if (takes.insert(root.index).second) work.push_back(root.index);
            }
    };
    for (const auto& [output, roots] : returned(f, flow)) require_owner(roots);
    for (std::size_t i = 0; i < values.size(); ++i) if (operation(i, BuiltinId::BoxCreate))
        for (const auto& [path, roots] : flow.values[argument(i).value]) require_owner(roots);
    while (!work.empty()) {
        const auto site = work.back();
        work.pop_back();
        require_owner(at(flow.values[argument(site).value], {}));
    }
    // A nested borrow depends on every outer owner, even when only the
    // innermost leaf remains live at a loop backedge.
    using Pins = std::set<std::size_t>;
    std::map<std::size_t, Pins> dependencies;
    for (auto i : loads) if (!takes.contains(i)) {
        const auto owner = argument(i).value;
        plan.pins.insert(owner);
        dependencies[i].insert(owner);
        // The Slice descriptor itself owns no storage. Keep each concrete
        // vector backing pinned through the last indexed loan, including
        // a re-slice forwarded by a helper and repeated loop sites.
        if (types.get(values[owner].type).kind == TypeKind::Slice)
            for (const auto& root : at(flow.values[owner], {})) {
                if (root.input) continue;
                const auto* view = std::get_if<TirSlice>(&values[root.index].kind);
                if (!view) continue;
                plan.pins.insert(view->object.value);
                dependencies[i].insert(view->object.value);
            }
    }
    bool changed;
    do {
        changed = false;
        for (auto& [site, pins] : dependencies) {
            const auto before = pins.size();
            for (const auto& root : at(flow.values[argument(site).value], {}))
                if (!root.input && dependencies.contains(root.index))
                    merge(pins, dependencies.at(root.index));
            changed |= pins.size() != before;
        }
    } while (changed);
    std::map<Carrier, Pins> loans;
    // Mark each non-owning carrier, including projections, forwarded calls
    // and bindings. An ambiguous join cannot choose a static drop policy.
    std::set<Carrier> owned;
    auto classify = [&](bool value, std::size_t index, ValueId source) {
        for (const auto& [path, roots] : flow.values[source.value]) {
            const Carrier slot{value, index, path};
            for (const auto& root : roots) {
                if (types.get(root.kind).kind == TypeKind::Slice) continue;
                if (!root.input && dependencies.contains(root.index)
                    && (!row_reads.contains(root.index) || native_leaf(types, root.kind))) {
                    // Slice paths (including the synthetic row summary)
                    // pin the backing but never correspond to a drop slot.
                    const auto& layout = shapes.get(values[source.value].type);
                    if (types.get(layout.at(path)).kind != TypeKind::Slice)
                        plan.borrowed.insert(slot);
                    merge(loans[slot], dependencies.at(root.index));
                } else owned.insert(slot);
            }
            if (plan.borrowed.contains(slot) && owned.contains(slot))
                reject(source.value, "cannot mix an owned value and a borrowed Box field or Vec resource in one binding");
        }
    };
    for (std::size_t i = 0; i < f.places.size(); ++i) if (f.places[i].parameter)
        for (const auto& [path, kind] : shapes.get(f.places[i].type)) owned.insert({false, i, path});
    for (std::uint32_t i = 0; i < values.size(); ++i) classify(true, i, ValueId{i});
    for (const auto& block : f.blocks) for (const auto& instr : block.instructions)
        if (const auto* assign = std::get_if<TirAssign>(&instr))
            classify(false, assign->place.value, assign->value);

    const auto alias = aliases(tir, f, summaries, shapes, nullptr, true, plan.pins);
    const auto live = liveness(tir, f, summaries, shapes, nullptr, true);
    for (auto block : analyze_control_flow(f).order) {
        const auto& source = f.blocks[block.value];
        auto relations = alias.incoming[block.value];
        std::size_t next = 0;
        for (std::size_t j = 0; j < source.instructions.size(); ++j) {
            finish_readers(source, j, next, alias, relations);
            const auto& instr = source.instructions[j];
            if (const auto* site = std::get_if<ValueId>(&instr)) {
                const auto i = site->value;
                const auto& value = values[i];
                const auto& after = live.after[block.value][j];
                for (const auto& [target, path] : writes(f, value, summaries)) {
                    if (plan.borrowed.contains({true, target.value, path}))
                        reject(i, "cannot mutate a borrowed Box field or Vec resource");
                    if (!types.native_vector(shapes.get(values[target.value].type).at(path))) continue;
                    const auto& links = relations.at(alias.ids.at({true, target.value, path}));
                    for (const auto& [slot, pins] : loans) {
                        bool used = (slot.value ? after.values : after.places)[slot.index].contains(slot.path);
                        if (const auto* call = std::get_if<TirCall>(&value.kind); slot.value && call)
                            for (auto arg : call->arguments) used |= arg.value == slot.index;
                        for (auto pin : pins)
                            if (!container_rules::edit[used][links.contains(alias.ids.at({true, pin, {}}))])
                                reject(i, "cannot change a Vec while a borrowed resource is still live");
                    }
                }
                auto forbid_escape = [&](ValueId arg, bool task = false) {
                    for (const auto& [path, kind] : shapes.get(values[arg.value].type)) {
                        if (task && loans.contains({true, arg.value, path}))
                            for (auto pin : loans.at({true, arg.value, path}))
                                if (types.is_box(values[pin].type))
                                    reject(i, "borrowed Box field cannot escape into a Task or lock");
                        // A projected native vector has an exclusive loan until join.
                        if (task && types.native_vector(kind)) continue;
                        if (plan.borrowed.contains({true, arg.value, path}))
                            reject(i, "borrowed Box field cannot escape into a Task or lock");
                    }
                };
                if (const auto* task = std::get_if<TirTaskCreate>(&value.kind))
                    for (auto arg : task->arguments) forbid_escape(arg, true);
                if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op &&
                    (op->builtin == BuiltinId::SyncCreate || op->builtin == BuiltinId::SyncReplace))
                    forbid_escape(op->arguments.back());

                // On a loop backedge an owner operand may be replaced before
                // its previous loan dies. Do not overwrite such a pin.
                if (plan.pins.contains(i)) {
                    for (const auto& [slot, pins] : loans)
                        if (pins.contains(i) && (slot.value ? after.values : after.places)[slot.index].contains(slot.path))
                            reject(i, "a borrowed Box field or Vec resource is still live across a loop iteration");
                }
                const bool row = row_stores.contains(i);
                if (row || takes.contains(i) || operation(i, BuiltinId::BoxCreate)) {
                    const auto arg = row ? std::get<TirBuiltinCall>(value.kind).arguments.back().value : argument(i).value;
                    auto& move = plan.moves[i];
                    for (const auto& [path, kind] : shapes.get(values[arg].type)) {
                        if (types.get(kind).kind == TypeKind::Slice) continue;
                        if (row && !native_leaf(types, kind)) continue;
                        const auto& roots = at(flow.values[arg], path);
                        if (roots.empty()) continue; // Inactive variant.
                        const bool borrowed = plan.borrowed.contains({true, arg, path});
                        if (!row && borrowed) reject(i, "cannot transfer a borrowed Box field");
                        bool parameter = false;
                        for (const auto& root : roots) {
                            if (root.input) {
                                if (!row) reject(i, "cannot transfer a borrowed parameter through Box");
                                parameter = true;
                                continue;
                            }
                            const auto* op = std::get_if<TirBuiltinCall>(&values[root.index].kind);
                            if (op && (op->builtin == BuiltinId::SyncRead || op->builtin == BuiltinId::SyncWrite
                                       || op->builtin == BuiltinId::SyncReplace))
                                reject(i, "cannot transfer a protected value through Box");
                        }
                        const auto& links = relations.at(alias.ids.at({true, arg, path}));
                        for (const auto& [slot, pins] : loans) {
                            if (!(slot.value ? after.values : after.places)[slot.index].contains(slot.path)) continue;
                            for (auto pin : pins)
                                if (links.contains(alias.ids.at({true, pin, {}})))
                                    reject(i, "cannot transfer a Box while its payload is borrowed");
                        }
                        const auto reader = links.lower_bound(alias.ids.size());
                        if (reader != links.end() && *reader < alias.ids.size() + alias.readers.size())
                            reject(i, "Box transfer conflicts with a live Task capture");
                        for (const auto& [slot, index] : alias.ids) {
                            if (!links.contains(index)) continue;
                            const auto& demand = (slot.value ? after.values : after.places)[slot.index];
                            const bool duplicate = slot.value && slot.index == arg && slot.path != path;
                            if (row) {
                                if (!container_rules::transfer[borrowed || parameter][!demand.empty()][duplicate]) {
                                    if (borrowed) reject(i, "cannot transfer a borrowed Vec resource");
                                    if (parameter) reject(i, "cannot transfer a borrowed parameter into a Vec");
                                    if (duplicate) reject(i, "a Vec row cannot own the same resource twice");
                                    reject(i, "Vec transfer conflicts with a live reference");
                                }
                            } else {
                                if (demand.contains(slot.path)) reject(i, "Box transfer conflicts with a live reference");
                                if (duplicate) reject(i, "a Box payload cannot own the same resource twice");
                            }
                            const auto type = slot.value ? values[slot.index].type : f.places[slot.index].type;
                            if (shapes.get(type).at(slot.path) == kind) move[path].push_back(slot);
                        }
                        check(!move[path].empty());
                    }
                }
            }
            transition(tir, f, instr, summaries, shapes, alias, relations);
        }
    }
    return plan;
}

// Both modes share only the local transition/projection rules. The verifier
// checks the supplied may facts with one replay of each block and grounds
// owner candidates separately, without recomputing full inference.
void run_aggregates(const Tir& tir, Analysis& analysis, const MemoryPlan* certificate, OwnershipReplay replay) {
    Shapes shapes{tir.types, {}, {}};
    std::vector<Summary> summaries(tir.functions.size());
    std::vector<bool> active(tir.functions.size());
    for (const auto& function : tir.functions) {
        const auto id = function.id.value;
        check(id < summaries.size() && &function == &tir.functions[id]);
        if (replay.waiting(id)) continue;
        active[id] = active_function(function, shapes);
        auto& summary = summaries[id];
        summary = external_summary(tir, function);
        // A restored summary is a fixed input to every changed caller. Never
        // extend the old fixed point with a changed recursive component.
        if (certificate ? replay.cached(id) : replay.find(id)) {
            const auto& saved = certificate ? certificate->functions[id].managed_identity
                                            : analysis.functions[id].managed_identity;
            check(bool(saved) == (active[id] || bool(function.foreign)));
            if (saved) summary = saved->summary;
            active[id] = false;
            continue;
        }
        if (certificate) {
            const auto& claimed = certificate->functions[id].managed_identity;
            check(bool(claimed) == (active[id] || bool(function.foreign)));
            if (function.foreign) {
                check(claimed->summary == summary && claimed->flow.incoming.empty() && claimed->flow.values.empty()
                    && claimed->flow.owners.empty() && claimed->alias_in.empty() && claimed->live_in.empty()
                    && claimed->lock_transfers.empty() && claimed->boxes == BoxPlan{});
            } else if (active[id]) {
                validate_summary(function, claimed->summary, shapes);
                validate_origins(tir, function, claimed->flow, shapes);
                summary = claimed->summary;
            }
        } else if (function.foreign) {
            auto foreign = std::make_shared<Certificate>();
            foreign->summary = summary;
            analysis.functions[id].managed_identity = std::move(foreign);
        }
    }
    if (!certificate) {
        bool changed;
        do {
            changed = false;
            for (const auto& function : tir.functions) if (active[function.id.value]) {
                auto& summary = summaries[function.id.value];
                const auto flow = origins(tir, function, summaries, shapes);
                changed |= add_outputs(summary, function, flow);
                changed |= add_writes(shapes, summary, function, flow, summaries);
                const auto live = liveness(tir, function, summaries, shapes);
                changed |= add_accesses(summary, function, live);
            }
        } while (changed);
    }

    for (const auto& function : tir.functions) if (active[function.id.value]) {
        const auto& summary = summaries[function.id.value];
        // A captured handle is a read loan even when a function returns an
        // alias that is subsequently passed to another (mutating) function.
        for (const auto& place : function.places) {
            if (!place.capture || !place.parameter) continue;
            const auto index = *place.parameter;
            if (!summary.writes.at(index).empty())
                throw DiagnosticError(DiagnosticKind::Semantic, "lambda captures are read-only", place.span);
            for (const auto& [output, dependencies] : summary.outputs) {
                for (const auto& dep : dependencies) if (dep.input && dep.parameter == index)
                    throw DiagnosticError(DiagnosticKind::Semantic, "lambda cannot return a borrowed mutable capture", place.span);
            }
        }
        auto& facts = analysis.functions[function.id.value];
        const auto* claimed = certificate ? certificate->functions[function.id.value].managed_identity.get() : nullptr;
        auto flow = origins(tir, function, summaries, shapes, claimed ? &claimed->flow : nullptr);
        auto live = liveness(tir, function, summaries, shapes, claimed ? &claimed->live_in : nullptr);
        const auto views = view_pins(function, summaries, shapes);
        auto alias = aliases(tir, function, summaries, shapes, claimed ? &claimed->alias_in : nullptr);
        if (claimed) {
            auto required = empty_summary(function);
            (void)add_outputs(required, function, flow);
            (void)add_writes(shapes, required, function, flow, summaries);
            (void)add_accesses(required, function, live);
            check(included(required, summary));
        }
        for (const auto& [output, dependencies] : summary.outputs) {
            const auto type = output.receiver ? function.parameters.front() : function.return_type;
            const auto leaf = shapes.get(type).find(output.path);
            if (leaf == shapes.get(type).end() || !tir.types.has_mutable_resource(leaf->second)) continue;
            for (const auto& dependency : dependencies) if (dependency.input)
                facts.resource_returns.push_back({output.receiver, output.path, dependency.parameter, dependency.path});
        }
        for (const auto block : analyze_control_flow(function).order) {
            auto relations = alias.incoming[block.value];
            const auto& instructions = function.blocks[block.value].instructions;
            std::size_t next = 0;
            for (std::size_t i = 0; i < instructions.size(); ++i) {
                finish_readers(function.blocks[block.value], i, next, alias, relations);
                auto mutate = [&](ValueId target, const Path& path, Span span) {
                    const auto target_id = carrier(alias, true, target.value, path);
                    if (target_id && alias.readonly_box && relations[*target_id].contains(*alias.readonly_box))
                        throw DiagnosticError(DiagnosticKind::Semantic, "cannot mutate a read-only Box binding", span);
                    if (target_id && !alias.readers.empty()) {
                        const auto& links = relations[*target_id];
                        const auto reader = links.lower_bound(alias.ids.size());
                        const bool captured = reader != links.end() && *reader < alias.ids.size() + alias.readers.size();
                        if (!container_rules::access[false][captured][true])
                            throw DiagnosticError(DiagnosticKind::Semantic, "resource mutation conflicts with a live Task capture", span);
                    }
                    // A synchronized field update extends all aliases. Only
                    // an outstanding Task access above can conflict with it.
                    if (target_id && tir.types.is_lock(shapes.get(function.values[target.value].type).at(path))) return;
                    const auto& roots = at(flow.values[target.value], path);
                    bool relevant = false;
                    for (const auto& root : roots) {
                        if ((mutable_origin(tir, root) || exclusive_capture(tir.types, root.kind))
                            && tir.types.get(root.kind).releaser != function.id) relevant = true;
                        // Use the actual written parameter paths from the
                        // callee summary. Writes to unrelated data are fine.
                        if (!root.input) {
                            const auto* op = std::get_if<TirBuiltinCall>(&function.values.at(root.index).kind);
                            if (op && op->builtin == BuiltinId::SyncRead && tir.types.is_storage(root.kind))
                                throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", span);
                        }
                    }
                    if (!relevant) return;
                    const auto& owners = at(flow.owners[target.value], path);
                    const auto owner = owners.size() == 1 ? std::optional{*owners.begin()} : std::nullopt;
                    // A dynamic subscript can select any element of one
                    // binding. Exempt its own slots only when they cannot
                    // also be aliases of one another.
                    bool indexed_owner = owners.size() > 1 && std::holds_alternative<TirArrayIndex>(function.values[target.value].kind);
                    if (indexed_owner) {
                        for (const auto& slot : owners) {
                            if (slot.place != owners.begin()->place || !tir.types.is_buffer_array(function.places[slot.place].type)) {
                                indexed_owner = false;
                                break;
                            }
                            const auto index = alias.ids.at({false, slot.place, slot.path});
                            for (const auto& other : owners)
                                if (other != slot && relations[index].contains(alias.ids.at({false, other.place, other.path}))) {
                                    indexed_owner = false;
                                    break;
                                }
                            if (!indexed_owner) break;
                        }
                    }
                    const auto& after = live.after[block.value][i];
                    auto overlaps = [&](bool value, std::size_t index, const Path& other) {
                        const auto id = carrier(alias, value, index, other);
                        return target_id && id && relations[*target_id].contains(*id);
                    };
                    auto conflict = [&] {
                        if (tir.types.native_vector(function.values[target.value].type))
                            throw DiagnosticError(DiagnosticKind::Semantic, "cannot change a Vec while a borrowed resource is still live", span);
                        throw DiagnosticError(DiagnosticKind::Semantic, "resource mutation conflicts with a live aggregate field or read reference", span);
                    };
                    bool overlap = false;
                    for (std::size_t j = 0; j < function.places.size(); ++j) for (const auto& needed : after.places[j])
                        if ((!owner || *owner != Location{j, needed}) && !(indexed_owner && owners.contains({j, needed}))
                            && overlaps(false, j, needed)) overlap = true;
                    for (std::size_t j = 0; j < function.values.size(); ++j) for (const auto& needed : after.values[j])
                        if (j != target.value || needed != path) {
                            // Values produced by this call observe its result, not
                            // a snapshot that existed before the mutation.
                            const auto* current = std::get_if<ValueId>(&instructions[i]);
                            if (current && std::holds_alternative<TirCall>(function.values[current->value].kind)) {
                                if (j == current->value) continue;
                                if (const auto* result = std::get_if<TirReceiver>(&function.values[j].kind); result && result->call == *current) continue;
                            }
                            if (overlaps(true, j, needed)) overlap = true;
                        }
                    // Primitive read-only/foreign permissions are checked by
                    // their existing passes; this rule handles leaf overlap.
                    if (!permission_rules::writes[false][overlap]) conflict();
                    if (owner || indexed_owner) facts.places[owners.begin()->place].mutability = BindingMutability::Mutable;
                };
                const auto& instruction = instructions[i];
                if (std::holds_alternative<TirAssign>(instruction)) {
                    // Binding changes are reflected in the checked alias transition.
                } else if (const auto* store = std::get_if<TirStore>(&instruction)) {
                    mutate(store->pointer, {}, store->span);
                    for (const auto& [path, roots] : flow.values[store->value.value]) { (void)path;
                        for (const auto& root : roots) if (mutable_origin(tir, root)) throw DiagnosticError(DiagnosticKind::Semantic, "managed aggregate pointer cannot escape through an indirect store", store->span);
                    }
                } else {
                    const auto id = std::get<ValueId>(instruction);
                    const auto& value = function.values[id.value];
                    if (const auto found = views.find(id.value); found != views.end())
                        check_view_reuse(function, shapes, alias, relations, live.after[block.value][i], id, found->second);
                    // Check places and previously evaluated operands. A
                    // matching explicit or scope join removes both markers.
                    if (!alias.exclusive.empty()) {
                        auto access = [&](bool temporary, std::size_t index, TypeId type) {
                            for (const auto& [path, kind] : shapes.get(type)) {
                                const auto& links = relations.at(alias.ids.at({temporary, index, path}));
                                const auto start = alias.ids.size() + alias.readers.size();
                                const auto marker = links.lower_bound(start);
                                const bool exclusive = marker != links.end() && *marker < start + alias.exclusive.size();
                                if (!container_rules::access[exclusive][false][false])
                                    throw DiagnosticError(DiagnosticKind::Semantic,
                                        "native Vec is exclusively borrowed by a live Task; join it before accessing this resource", value.span);
                            }
                            return true;
                        };
                        analysis_detail::reads(value.kind,
                            [&](ValueId arg) { return access(true, arg.value, function.values[arg.value].type); },
                            [&](PlaceId arg) { return access(false, arg.value, function.places[arg.value].type); });
                    }
                    if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind); op && vector_store(*op)) {
                        const auto target = op->arguments.front().value;
                        if (tir.types.contains_slice(function.values[target].type))
                            for (const auto& root : at(flow.values[target], {}))
                                if (root.input) throw DiagnosticError(DiagnosticKind::Semantic,
                                    "cannot store a borrowed view into a caller-owned Vec", value.span);
                    }
                    if (const auto* op = std::get_if<TirBuiltinCall>(&value.kind)) {
                        if (const auto lock = guard_owner(function, *op, shapes))
                            mutate(*lock, {}, value.span);
                    }
                    call_conflicts(value, summaries, [&](ValueId w, const Path& wp, ValueId r, const Path& rp) {
                        const auto writer = alias.ids.at({true, w.value, wp});
                        const auto reader = alias.ids.at({true, r.value, rp});
                        if (relations[writer].contains(reader))
                            throw DiagnosticError(DiagnosticKind::Semantic,
                                "lock update conflicts with a live Task access through another argument", value.span);
                    });
                    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind))
                        for (const auto& loan : summaries[task->function.value].lock_borrows)
                            mutate(task->arguments[loan.lock], loan.lock_path, value.span);
                    for (const auto& [target, path] : writes(function, value, summaries)) {
                        mutate(target, path, value.span);
                    }
                    if (const auto* call = std::get_if<TirCall>(&value.kind); call && !tir.functions[call->function.value].foreign)
                        for (std::size_t w = 0; w < call->arguments.size(); ++w) for (const auto& path : summaries[call->function.value].writes[w]) {
                            if (tir.types.is_lock(shapes.get(function.values[call->arguments[w].value].type).at(path))) continue;
                            bool relevant = false;
                            for (const auto& root : at(flow.values[call->arguments[w].value], path))
                                if ((mutable_origin(tir, root) || exclusive_capture(tir.types, root.kind))
                                    && tir.types.get(root.kind).releaser != function.id) relevant = true;
                            const auto target = carrier(alias, true, call->arguments[w].value, path);
                            if (!relevant || !target) continue;
                            for (std::size_t j = 0; j < call->arguments.size(); ++j) for (const auto& needed : summaries[call->function.value].accesses[j]) {
                                const auto other = carrier(alias, true, call->arguments[j].value, needed);
                                if ((j != w || needed != path) && other && relations[*target].contains(*other))
                                    throw DiagnosticError(DiagnosticKind::Semantic, "overlapping aggregate resource arguments during mutation", value.span);
                            }
                        }
                    if (const auto* construct = std::get_if<TirConstruct>(&value.kind); construct && tir.types.get(value.type).resource)
                        for (const auto argument : construct->arguments) for (const auto& [path, roots] : flow.values[argument.value]) { (void)path;
                            for (const auto& root : roots) if (mutable_origin(tir, root)) throw DiagnosticError(DiagnosticKind::Semantic, "managed resource pointer requires an ownership transfer contract", value.span);
                        }
                }
                transition(tir, function, instruction, summaries, shapes, alias, relations);
            }
            if (const auto* result = std::get_if<TirReturn>(&function.blocks[block.value].terminator); result && result->value && tir.types.get(function.return_type).kind == TypeKind::Pointer)
                for (const auto& [path, roots] : flow.values[result->value->value]) { (void)path;
                    for (const auto& root : roots) if (mutable_origin(tir, root)) throw DiagnosticError(DiagnosticKind::Semantic, "managed aggregate pointer return awaits a lifetime dependency contract", function.values[result->value->value].span);
                }
        }
        check_slice_reuse(tir, function, flow, live.after,
            claimed ? certificate->functions[function.id.value].array_backings : facts.array_backings);
        // Borrowed slots suppress drops. A may-origin overapproximation
        // alone cannot justify this decision, so ground the plan on replay.
        const bool check_boxes = claimed && std::ranges::any_of(function.values, [&](const auto& value) {
            const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
            if (std::holds_alternative<TirSliceIndex>(value.kind)
                && (tir.types.has_native(value.type) || tir.types.native_vector(value.type))) return true;
            if (op && (vector_store(*op) || storage_action(op->builtin) == StorageAction::LoadElement)
                && tir.types.restricted_vector(function.values[op->arguments.front().value].type)) return true;
            return op && (op->builtin == BuiltinId::BoxCreate || op->builtin == BuiltinId::BoxGet)
                && tir.types.is_resource(value.type);
        });
        auto boxes = check_boxes ? box_plan(tir, function, origins(tir, function, summaries, shapes), summaries, shapes, views)
                                 : box_plan(tir, function, flow, summaries, shapes, views);
        auto transfers = lock_transfers(tir, function, flow, summaries, shapes, boxes.pins);
        if (claimed) check(claimed->lock_transfers == transfers && claimed->boxes == boxes);
        else {
            auto proved = std::make_shared<Certificate>();
            proved->boxes = std::move(boxes);
            proved->lock_transfers = std::move(transfers);
            proved->summary = summary;
            proved->flow = std::move(flow);
            proved->live_in = std::move(live.incoming);
            proved->alias_in = std::move(alias.incoming);
            facts.managed_identity = std::move(proved);
        }
    }
}
}

void analyze_aggregates(const Tir& tir, Analysis& analysis, OwnershipReplay replay) {
    run_aggregates(tir, analysis, nullptr, replay);
}

bool check_managed_identities(const Tir& tir, const MemoryPlan& plan, OwnershipReplay replay) {
    if (plan.functions.size() != tir.functions.size()) return false;
    Analysis scratch;
    scratch.functions.resize(tir.functions.size());
    for (std::size_t i = 0; i < tir.functions.size(); ++i)
        scratch.functions[i].places.resize(tir.functions[i].places.size());
    try { run_aggregates(tir, scratch, &plan, replay); }
    catch (const DiagnosticError&) { return false; }
    catch (const std::out_of_range&) { return false; }
    return true;
}

bool verify_managed_identities(const Tir& tir, const MemoryPlan& plan) {
    return check_managed_identities(tir, plan, {});
}
}
