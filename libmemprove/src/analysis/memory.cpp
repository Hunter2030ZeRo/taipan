#include "analysis/memory.hpp"
#include "taipan/semantic/math.hpp"
#include "taipan/semantic/bits.hpp"
#include "taipan/semantic/hosted.hpp"
#include "task.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <numeric>
#include <thread>

#include "taipan/support/utf8.h"

#include "taipan/support/diagnostic.hpp"

namespace taipan {
void analyze_pointers(const Tir& tir, Analysis& analysis, OwnershipReplay replay);

Analysis analyze_memory(const Tir& tir, const AnalysisOptions& options) {
    std::vector<unsigned> layouts(tir.types.size());
    std::function<void(TypeId)> validate_layout = [&](TypeId id) {
        const auto& type = tir.types.get(id);
        if (type.kind != TypeKind::Struct && type.kind != TypeKind::Array && !tir.types.is_sum(id)) return;
        if (layouts[id.value] == 2) return;
        if (layouts[id.value] == 1) throw DiagnosticError(DiagnosticKind::Internal, "recursive non-Copy place layout in TIR", {});
        layouts[id.value] = 1;
        for (const auto field : type.parameters) validate_layout(field);
        layouts[id.value] = 2;
    };
    for (std::size_t i = 0; i < tir.types.size(); ++i) validate_layout(TypeId{static_cast<std::uint32_t>(i)});
    for (std::size_t i = 0; i < tir.types.size(); ++i) {
        const TypeId id{static_cast<std::uint32_t>(i)};
        const auto& type = tir.types.get(id);
        if (type.kind == TypeKind::Array && !tir.types.is_buffer_array(id) && !tir.types.is_copy_value(type.parameters.front()))
            throw DiagnosticError(DiagnosticKind::Internal, "managed array element in TIR", {});
        if ((tir.types.is_vec(id) || type.kind == TypeKind::Slice) &&
            (type.parameters.size() != 1 || !tir.types.is_vector_element(type.parameters.front())))
            throw DiagnosticError(DiagnosticKind::Internal, "unsupported TIR sequence element", {});
        if (tir.types.is_collection(id) && (type.parameters.size() != (type.kind == TypeKind::Set ? 1u : 2u)
            || !tir.types.is_hash_key(type.parameters.front())
            || (type.kind == TypeKind::HashMap && !tir.types.is_map_value(type.parameters.back()))))
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR collection type", {});
        if (tir.types.is_lock(id) && (type.parameters.size() != 1 || !tir.types.is_lock_payload(type.parameters.front())))
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR lock payload", {});
        if (type.kind == TypeKind::Box && (type.parameters.size() != 1 || !tir.types.is_box_payload(type.parameters.front())))
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Box payload", {});
        if (!type.resource) continue;
        if (type.kind != TypeKind::Struct || type.parameters.empty() || !type.releaser || type.releaser->value >= tir.functions.size())
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR resource release contract", {});
        const auto& release = tir.functions[type.releaser->value];
        if (release.foreign || release.mutates_receiver || release.parameters != std::vector<TypeId>{id} || release.return_type != tir.types.void_type())
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR release function signature", {});
        for (const auto field : type.parameters)
            if (!tir.types.is_numeric(field) && field != tir.types.boolean() && field != tir.types.character() && tir.types.get(field).kind != TypeKind::Pointer)
                throw DiagnosticError(DiagnosticKind::Internal, "unsupported TIR resource representation", {});
    }
    Analysis result;
    auto analyze_function = [&](const TirFunction& function) -> FunctionAnalysis {
        if (options.replay.waiting(function.id.value)) return {};
        if (auto* saved = options.replay.find(function.id.value)) return std::move(saved->facts);
        if (function.foreign) {
            if (!function.foreign_contracts.empty() && function.foreign_contracts.size() != function.parameters.size())
                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR foreign contract parameter count", {});
            for (std::size_t i = 0; i < function.foreign_contracts.size(); ++i) {
                const auto& contract = function.foreign_contracts[i];
                if ((contract.access != ForeignAccess::Unknown || contract.noescape) && tir.types.get(function.parameters[i]).kind != TypeKind::Pointer)
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR pointer access contract", {});
            }
            FunctionAnalysis analysis;
            analysis.effects.may_allocate = !function.no_alloc;
            return analysis;
        }
        if (function.mutates_receiver && (function.parameters.empty()
            || tir.types.get(function.parameters.front()).kind != TypeKind::Struct))
            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR changing receiver type", {});
        FunctionAnalysis analysis;
        analysis.places.resize(function.places.size());
        const auto flow = analyze_control_flow(function);
        const auto place_count = function.places.size();
        std::vector<PlaceId> groups(place_count);
        for (std::size_t i = 0; i < place_count; ++i)
            groups[i] = PlaceId{static_cast<std::uint32_t>(i)};
        auto group = [&](PlaceId place) {
            auto root = place;
            while (groups[root.value] != root) root = groups[root.value];
            while (groups[place.value] != root) {
                const auto next = groups[place.value];
                groups[place.value] = root;
                place = next;
            }
            return root;
        };
        analysis.blocks.resize(function.blocks.size());
        std::vector<bool> parameters(place_count);
        for (std::size_t i = 0; i < function.places.size(); ++i) {
            const auto& place = function.places[i];
            if (tir.types.is_resource(place.type) || tir.types.get(place.type).kind == TypeKind::Executor
                || tir.types.get(place.type).kind == TypeKind::Task) analysis.places[i].ownership = Ownership::NonCopy;
            else if (!tir.types.is_copy_value(place.type)) {
                throw DiagnosticError(DiagnosticKind::Semantic, "no proven memory plan for non-scalar or non-Copy place", place.span);
            }
            parameters[i] = place.parameter.has_value();
        }
        std::vector<std::vector<bool>> definitions(function.blocks.size(),
            std::vector<bool>(function.values.size(), true));
        std::vector<std::vector<bool>> generated(function.blocks.size(),
            std::vector<bool>(function.values.size()));
        std::vector<std::vector<bool>> assigned(function.blocks.size(),
            std::vector<bool>(place_count));
        std::vector<bool> seen(function.values.size());
        for (const auto& block : function.blocks) {
            auto& facts = analysis.blocks[block.id.value];
            facts.initialized_out.assign(place_count, true);
            facts.live_in.resize(place_count);
            facts.live_out.resize(place_count);
            for (const auto& instruction : block.instructions) {
                if (std::holds_alternative<TirStore>(instruction)) continue;
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    assigned[block.id.value].at(assign->place.value) = true;
                } else {
                    const auto id = std::get<ValueId>(instruction);
                    if (seen.at(id.value)) {
                        throw DiagnosticError(DiagnosticKind::Internal, "duplicate TIR value definition",
                                              function.values.at(id.value).span);
                    }
                    seen[id.value] = true;
                    generated[block.id.value][id.value] = true;
                }
            }
        }
        bool flow_changed;
        do {
            flow_changed = false;
            for (const auto block_id : flow.order) {
                const auto index = block_id.value;
                auto initialized = parameters;
                auto defined = std::vector<bool>(function.values.size());
                if (block_id != function.entry) {
                    initialized.assign(place_count, true);
                    defined.assign(function.values.size(), true);
                    for (const auto predecessor : flow.predecessors[index]) {
                        for (std::size_t j = 0; j < place_count; ++j)
                            initialized[j] = initialized[j] && analysis.blocks[predecessor.value].initialized_out[j];
                        for (std::size_t j = 0; j < defined.size(); ++j)
                            defined[j] = defined[j] && definitions[predecessor.value][j];
                    }
                }
                analysis.blocks[index].initialized_in = initialized;
                analysis.blocks[index].defined_in = defined;
                for (std::size_t j = 0; j < place_count; ++j)
                    initialized[j] = initialized[j] || assigned[index][j];
                for (std::size_t j = 0; j < defined.size(); ++j)
                    defined[j] = defined[j] || generated[index][j];
                flow_changed |= initialized != analysis.blocks[index].initialized_out
                             || defined != definitions[index];
                analysis.blocks[index].initialized_out = std::move(initialized);
                definitions[index] = std::move(defined);
            }
        } while (flow_changed);
        // Vec indexing and Slice indexing use the same field policies.
        // A native child moves or borrows as one handle, but replacing
        // or dropping the detached child can run every nested releaser.
        auto element_effects = [&](TypeId element, BuiltinId op) {
            auto visit = [&](auto&& self, TypeId id, bool clone) -> void {
                if (!tir.types.is_resource(id)) return;
                const auto& type = tir.types.get(id);
                if (type.resource) {
                    if (op != BuiltinId::VecRead) analysis.effects.calls.push_back(*type.releaser);
                } else if (tir.types.native_vector(id)) {
                    if (op != BuiltinId::VecRead) self(self, tir.types.vector_base(id), false);
                } else if (type.kind == TypeKind::Struct) {
                    for (auto field : type.parameters) self(self, field, clone);
                } else if (clone) analysis.effects.may_allocate = true;
            };
            visit(visit, element, op != BuiltinId::VecPop);
        };
        std::vector<std::vector<bool>> uses(function.blocks.size(), std::vector<bool>(place_count));
        std::vector<std::vector<bool>> writes(function.blocks.size(), std::vector<bool>(place_count));
        std::size_t position = 0;
        for (const auto block_id : flow.order) {
            const auto index = block_id.value;
            auto initialized = analysis.blocks[index].initialized_in;
            auto defined = analysis.blocks[index].defined_in;
            auto use = [&](ValueId id, Span span) -> const TirValue& {
                if (id.value >= defined.size() || !defined[id.value]) {
                    throw DiagnosticError(DiagnosticKind::Internal, "TIR value does not dominate use", span);
                }
                return function.values[id.value];
            };
            for (const auto& instruction : function.blocks[index].instructions) {
                if (const auto* store = std::get_if<TirStore>(&instruction)) {
                    const auto& pointer = tir.types.get(use(store->pointer, store->span).type);
                    if (pointer.kind != TypeKind::Pointer || pointer.parameters.front() != use(store->value, store->span).type)
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR pointer store", store->span);
                } else if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    const auto& place = function.places.at(assign->place.value);
                    const auto span = assign->span.end > assign->span.start ? assign->span : place.span;
                    const auto& assigned = use(assign->value, span);
                    if (assigned.type != place.type) {
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR assignment type", span);
                    }
                    if (initialized.at(assign->place.value)) {
                        auto& info = analysis.places.at(assign->place.value);
                        info.mutability = BindingMutability::Mutable;
                    } else if (const auto* read = std::get_if<TirRead>(&assigned.kind)) {
                        const auto destination = group(assign->place);
                        const auto source = group(read->place);
                        if (destination.value < source.value)
                            groups[source.value] = destination;
                        else
                            groups[destination.value] = source;
                    }
                    initialized.at(assign->place.value) = true;
                    writes[index].at(assign->place.value) = true;
                } else {
                    const auto id = std::get<ValueId>(instruction);
                    const auto& value = function.values.at(id.value);
                    if (const auto* character = std::get_if<TirChar>(&value.kind))
                        if (value.type != tir.types.character() || !taipan_unicode_scalar_valid(character->value))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR char literal", value.span);
                    if (const auto* address = std::get_if<TirAddress>(&value.kind)) {
                        analysis.places.at(address->place.value).address_taken = true;
                        const auto& place = function.places.at(address->place.value);
                        if (!tir.types.is_copy_value(place.type)) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR addressable type", value.span);
                        if (!initialized.at(address->place.value)) throw DiagnosticError(DiagnosticKind::Semantic, "address of uninitialized place", value.span);
                        auto target_type = place.type;
                        for (const auto field : address->fields) {
                            if (tir.types.get(target_type).kind != TypeKind::Struct || field >= tir.types.get(target_type).parameters.size())
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR address field", value.span);
                            target_type = tir.types.get(target_type).parameters[field];
                        }
                        const auto& pointer = tir.types.get(value.type);
                        if (pointer.kind != TypeKind::Pointer || pointer.parameters.front() != target_type)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR address type", value.span);
                        uses[index][address->place.value] = true;
                    }
                    if (const auto* load = std::get_if<TirLoad>(&value.kind)) {
                        const auto& pointer = tir.types.get(use(load->pointer, value.span).type);
                        if (pointer.kind != TypeKind::Pointer || pointer.parameters.front() != value.type)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR pointer load", value.span);
                    }
                    auto read_place = [&](PlaceId place) {
                        if (!initialized.at(place.value)) {
                            throw DiagnosticError(DiagnosticKind::Semantic, "read of uninitialized place", value.span);
                        }
                        analysis.places.at(place.value).last_read = position;
                        if (!writes[index].at(place.value)) uses[index].at(place.value) = true;
                    };
                    if (const auto* read = std::get_if<TirRead>(&value.kind)) read_place(read->place);
                    if (const auto* binary = std::get_if<TirBinary>(&value.kind)) {
                        (void)use(binary->lhs, value.span);
                        (void)use(binary->rhs, value.span);
                    }
                    if (const auto* unary = std::get_if<TirNegate>(&value.kind))
                        if (use(unary->operand, value.span).type != value.type || !tir.types.is_numeric(value.type))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR negation", value.span);
                    if (const auto* unary = std::get_if<TirBitNot>(&value.kind))
                        if (use(unary->operand, value.span).type != value.type || !tir.types.is_integer(value.type))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR bitwise inversion", value.span);
                    if (const auto* construct = std::get_if<TirConstruct>(&value.kind)) {
                        const auto& type = tir.types.get(value.type);
                        if (type.kind != TypeKind::Struct || construct->arguments.size() != type.parameters.size()
                            || construct->fields.size() != type.parameters.size())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR struct construction", value.span);
                        std::vector<bool> filled(type.parameters.size());
                        if (type.resource) {
                            if (!type.releaser) throw DiagnosticError(DiagnosticKind::Internal, "resource is missing its release function", value.span);
                            analysis.effects.calls.push_back(*type.releaser);
                        }
                        for (std::size_t i = 0; i < construct->arguments.size(); ++i) {
                            const auto index = construct->fields[i];
                            if (index >= filled.size() || filled[index]
                                || use(construct->arguments[i], value.span).type != type.parameters[index])
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR struct field initializer", value.span);
                            filled[index] = true;
                        }
                    }
                    if (const auto* array = std::get_if<TirArray>(&value.kind)) {
                        const auto& type = tir.types.get(value.type);
                        if (type.kind != TypeKind::Array || !type.array_length || array->elements.size() != *type.array_length)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR array construction", value.span);
                        for (const auto element : array->elements)
                            if (use(element, value.span).type != type.parameters.front())
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR array element", value.span);
                    }
                    auto array_index = [&](ValueId object, ValueId index) {
                        const auto& type = tir.types.get(use(object, value.span).type);
                        if (type.kind != TypeKind::Array || !tir.types.is_integer(use(index, value.span).type))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR array index", value.span);
                        return type.parameters.front();
                    };
                    if (const auto* index = std::get_if<TirArrayIndex>(&value.kind))
                        if (value.type != array_index(index->object, index->index))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR array projection", value.span);
                    if (const auto* update = std::get_if<TirArrayUpdate>(&value.kind)) {
                        const auto element = array_index(update->object, update->index);
                        if (value.type != function.values.at(update->object.value).type || use(update->value, value.span).type != element)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR array update", value.span);
                    }
                    if (const auto* slice = std::get_if<TirSlice>(&value.kind)) {
                        auto container = use(slice->object, value.span).type;
                        for (const auto index : slice->indices) {
                            if (!tir.types.is_vec(container) || !tir.types.is_integer(use(index, value.span).type))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec slice path", value.span);
                            container = tir.types.get(container).parameters.front();
                            if (!tir.types.is_vec(container))
                                throw DiagnosticError(DiagnosticKind::Internal, "expected a nested Vec", value.span);
                        }
                        const auto element = tir.types.slice_element(container);
                        if (!element || tir.types.get(value.type).kind != TypeKind::Slice
                            || tir.types.get(value.type).parameters.front() != *element)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR slice construction", value.span);
                        for (const auto part : {slice->start, slice->stop, slice->step})
                            if (part && use(*part, value.span).type != tir.types.i64())
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR slice bound", value.span);
                    }
                    if (const auto* index = std::get_if<TirSliceIndex>(&value.kind)) {
                        const auto& source = tir.types.get(use(index->object, value.span).type);
                        if (source.kind != TypeKind::Slice || !tir.types.is_integer(use(index->index, value.span).type)
                            || value.type != source.parameters.front())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR slice index", value.span);
                        element_effects(value.type, BuiltinId::VecRead);
                    }
                    if (std::holds_alternative<TirNone>(value.kind) && value.type != tir.types.none())
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR None value", value.span);
                    if (const auto* construct = std::get_if<TirEnumConstruct>(&value.kind)) {
                        const auto& type = tir.types.get(value.type);
                        if (!tir.types.is_sum(value.type) || construct->variant >= type.variant_sizes.size()
                            || construct->arguments.size() != type.variant_sizes[construct->variant])
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR enum construction", value.span);
                        const auto offset = tir.types.variant_offset(value.type, construct->variant);
                        for (std::size_t i = 0; i < construct->arguments.size(); ++i)
                            if (use(construct->arguments[i], value.span).type != type.parameters[offset + i])
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR enum payload type", value.span);
                    }
                    if (const auto* tag = std::get_if<TirTag>(&value.kind))
                        if (!tir.types.is_sum(use(tag->object, value.span).type) || value.type != tir.types.u32())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR enum tag", value.span);
                    if (const auto* field = std::get_if<TirEnumField>(&value.kind)) {
                        const auto object_type = use(field->object, value.span).type;
                        const auto& type = tir.types.get(object_type);
                        if (!tir.types.is_sum(object_type) || field->index >= type.parameters.size() || type.parameters[field->index] != value.type)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR enum projection", value.span);
                    }
                    if (const auto* field = std::get_if<TirField>(&value.kind)) {
                        const auto& type = tir.types.get(use(field->object, value.span).type);
                        if (type.kind != TypeKind::Struct || field->index >= type.parameters.size()
                            || value.type != type.parameters[field->index])
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR field extraction", value.span);
                    }
                    if (const auto* update = std::get_if<TirUpdateField>(&value.kind)) {
                        const auto& object = use(update->object, value.span);
                        const auto& type = tir.types.get(object.type);
                        if (type.kind != TypeKind::Struct || value.type != object.type
                            || update->index >= type.parameters.size()
                            || use(update->value, value.span).type != type.parameters[update->index])
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR field update", value.span);
                    }
                    if (const auto* receiver = std::get_if<TirReceiver>(&value.kind)) {
                        const auto& source = use(receiver->call, value.span);
                        const auto* call = std::get_if<TirCall>(&source.kind);
                        if (!call || !tir.functions.at(call->function.value).mutates_receiver
                            || tir.functions.at(call->function.value).parameters.empty()
                            || value.type != tir.functions.at(call->function.value).parameters.front())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR receiver result", value.span);
                    }
                    if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                        const auto& callee = tir.functions.at(call->function.value);
                        if (call->arguments.size() != callee.parameters.size() || value.type != callee.return_type)
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR call signature", value.span);
                        for (std::size_t i = 0; i < call->arguments.size(); ++i)
                            if (use(call->arguments[i], value.span).type != callee.parameters[i])
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR call argument type", value.span);
                        analysis.effects.calls.push_back(call->function);
                    }
                    if (const auto* executor = std::get_if<TirExecutorCreate>(&value.kind)) {
                        if (tir.types.get(value.type).kind != TypeKind::Executor
                            || (executor->mode != ExecutorMode::Local && executor->mode != ExecutorMode::Pool && executor->mode != ExecutorMode::Thread)
                            || (executor->mode == ExecutorMode::Pool) != executor->workers.has_value()
                            || (executor->workers && use(*executor->workers, value.span).type != tir.types.i64()))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR executor creation", value.span);
                        analysis.effects.may_allocate = true;
                    }
                    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
                        if (!analysis_detail::valid_task_signature(tir, function, value.type, *task))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR task signature", value.span);
                        (void)use(task->executor, value.span);
                        for (const auto argument : task->arguments) (void)use(argument, value.span);
                        analysis.effects.calls.push_back(task->function);
                        analysis.effects.may_allocate = true;
                        analysis.effects.may_spawn = true;
                        // Every scoped task has an explicit or automatic join.
                        analysis.effects.may_suspend = true;
                    }
                    if (const auto* join = std::get_if<TirTaskJoin>(&value.kind)) {
                        if (!analysis_detail::valid_task_join(tir, function, value.type, *join))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Task join", value.span);
                        (void)use(join->task, value.span);
                        read_place(join->handle);
                    }
                    if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
                        for (const auto argument : call->arguments) (void)use(argument, value.span);
                        switch (call->builtin) {
                        case BuiltinId::AllocAllocate:
                        case BuiltinId::AllocDeallocate: {
                            const bool allocate = call->builtin == BuiltinId::AllocAllocate;
                            const auto& args = call->arguments;
                            if (args.size() > 1 || (!allocate && (args.empty() || value.type != tir.types.void_type()))
                                || (allocate && !args.empty() && !tir.types.is_integer(use(args.front(), value.span).type)))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR allocator arguments", value.span);
                            const auto& pointer = tir.types.get(allocate ? value.type : use(args.front(), value.span).type);
                            if (pointer.kind != TypeKind::Pointer || !tir.types.is_plain_data(pointer.parameters.front()))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR allocator pointer", value.span);
                            analysis.effects.may_allocate |= allocate;
                            break;
                        }
                        case BuiltinId::PtrNull: case BuiltinId::PtrIsNull:
                        case BuiltinId::PtrEqual: case BuiltinId::PtrOffset: {
                            const bool null = call->builtin == BuiltinId::PtrNull;
                            const bool offset = call->builtin == BuiltinId::PtrOffset;
                            const auto count = null ? 0u : call->builtin == BuiltinId::PtrIsNull ? 1u : 2u;
                            if (call->arguments.size() != count)
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR core.ptr argument count", value.span);
                            const auto pointer = null ? value.type : use(call->arguments[0], value.span).type;
                            const auto& type = tir.types.get(pointer);
                            if (type.kind != TypeKind::Pointer || type.parameters.size() != 1
                                || type.parameters.front() == tir.types.void_type() || tir.types.is_resource(type.parameters.front())
                                || tir.types.get(type.parameters.front()).kind == TypeKind::Slice
                                || value.type != (null || offset ? pointer : tir.types.boolean())
                                || (call->builtin == BuiltinId::PtrEqual && use(call->arguments[1], value.span).type != pointer)
                                || (offset && (tir.types.get(type.parameters.front()).kind == TypeKind::Opaque
                                    || !tir.types.is_integer(use(call->arguments[1], value.span).type))))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR core.ptr types", value.span);
                            break;
                        }
                        case BuiltinId::MemSizeOf: case BuiltinId::MemAlignOf:
                            if (!call->arguments.empty() || value.type != tir.types.usize() || !call->type_argument
                                || call->type_argument->value >= tir.types.size() || !tir.types.has_plain_layout(*call->type_argument))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR layout query", value.span);
                            break;
                        case BuiltinId::MemCopy: case BuiltinId::MemFill: {
                            if (call->arguments.size() != 3 || call->type_argument || value.type != tir.types.void_type())
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR memory operation", value.span);
                            auto argument = [&](std::size_t i) { return function.values.at(call->arguments[i].value).type; };
                            const auto& destination = tir.types.get(argument(0));
                            if (destination.kind != TypeKind::Pointer || !tir.types.is_integer(argument(2))
                                || (call->builtin == BuiltinId::MemFill
                                    ? destination.parameters.front() != tir.types.u8() || argument(1) != tir.types.u8()
                                    : !tir.types.is_plain_data(destination.parameters.front()) || argument(1) != argument(0)))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR memory operands", value.span);
                            break;
                        }
                        case BuiltinId::CString:
                            if (call->arguments.size() != 1 || use(call->arguments.front(), value.span).type != tir.types.string()
                                || tir.types.get(value.type).kind != TypeKind::Pointer)
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid temporary C string", value.span);
                            analysis.effects.may_allocate = true;
                            break;
                        case BuiltinId::TaskYield:
                        case BuiltinId::TaskWaitReadable:
                        case BuiltinId::TaskWaitWritable:
                        case BuiltinId::TaskReadByte:
                        case BuiltinId::TaskWriteByte:
                            analysis.effects.may_suspend = true;
                            [[fallthrough]];
                        case BuiltinId::Print:
                        case BuiltinId::SyncCreate:
                        case BuiltinId::BoxCreate:
                        case BuiltinId::CollectionCreate:
                        case BuiltinId::MapWrite:
                        case BuiltinId::SetAdd:
                        case BuiltinId::StorageReallocate:
                        case BuiltinId::VecCreate:
                        case BuiltinId::VecAppend:
                        case BuiltinId::BufferCreate:
                        case BuiltinId::Bin:
                        case BuiltinId::Oct:
                        case BuiltinId::Hex:
                        case BuiltinId::StringFromChar:
                        case BuiltinId::Chr:
                        case BuiltinId::StringConcat:
                        case BuiltinId::StringRepeat:
                        case BuiltinId::StringIndex:
                        case BuiltinId::StringSlice:
                        case BuiltinId::StringSplit:
                        case BuiltinId::StringRSplit:
                        case BuiltinId::StringSplitLines:
                        case BuiltinId::StringJoin:
                        case BuiltinId::StringReplace:
                        case BuiltinId::StringStrip:
                        case BuiltinId::StringLStrip:
                        case BuiltinId::StringRStrip:
                        case BuiltinId::StringCasefold:
                        case BuiltinId::StringUpper:
                        case BuiltinId::StringLower:
                            analysis.effects.may_allocate = true;
                            break;
                        case BuiltinId::StringConvert:
                            // TIR folds the empty, None and identity conversions.
                            // Booleans select one of two static strings.
                            analysis.effects.may_allocate |= use(call->arguments.at(0), value.span).type != tir.types.boolean();
                            break;
                        case BuiltinId::FloatConvert:
                            if (!call->arguments.empty()) {
                                const auto source = use(call->arguments.front(), value.span).type;
                                analysis.effects.may_allocate |= source == tir.types.string() || source == tir.types.string_literal();
                            }
                            break;
                        case BuiltinId::MapGet:
                        case BuiltinId::MapRead:
                            analysis.effects.may_allocate |= tir.types.is_resource(value.type);
                            break;
                        case BuiltinId::StorageCapacity:
                            break;
                        case BuiltinId::StorageRelease: {
                            const auto root = use(call->arguments.at(0), value.span).type;
                            element_effects(tir.types.vector_base(root), BuiltinId::VecPop);
                            break;
                        }
                        case BuiltinId::StorageInitialize:
                        case BuiltinId::VecRead:
                        case BuiltinId::VecWrite:
                        case BuiltinId::VecPop: {
                            const auto element = storage_action(call->builtin) == StorageAction::StoreElement
                                ? use(call->arguments.back(), value.span).type : value.type;
                            element_effects(element, call->builtin);
                            break;
                        }
                        case BuiltinId::CollectionLength:
                        case BuiltinId::CollectionContains:
                        case BuiltinId::CollectionRemove:
                        case BuiltinId::VecLength:
                        case BuiltinId::SyncRead:
                        case BuiltinId::SyncWrite:
                        case BuiltinId::SyncReplace:
                        case BuiltinId::SyncUnlock:
                        case BuiltinId::BoxGet:
                        case BuiltinId::BoxSet:
                        case BuiltinId::BufferRead:
                        case BuiltinId::BufferWrite:
                        case BuiltinId::BufferLength:
                        case BuiltinId::Length:
                        case BuiltinId::StringRFind:
                        case BuiltinId::StringFind:
                        case BuiltinId::StringCount:
                        case BuiltinId::StringIsAlpha:
                        case BuiltinId::StringIsAlnum:
                        case BuiltinId::StringIsAscii:
                        case BuiltinId::StringIsDecimal:
                        case BuiltinId::StringIsDigit:
                        case BuiltinId::StringIsNumeric:
                        case BuiltinId::StringIsSpace:
                        case BuiltinId::StringIsLower:
                        case BuiltinId::StringIsUpper:
                        case BuiltinId::StringIsTitle:
                        case BuiltinId::StringIsPrintable:
                        case BuiltinId::StringStartsWith:
                        case BuiltinId::StringEndsWith:
                        case BuiltinId::Float32:
                        case BuiltinId::Float64:
                        case BuiltinId::CharConvert:
                        case BuiltinId::IntegerConvert:
                        case BuiltinId::IntConvert:
                        case BuiltinId::BoolConvert:
                        case BuiltinId::Abs:
                        case BuiltinId::Min:
                        case BuiltinId::Max:
                        case BuiltinId::Sum:
                        case BuiltinId::All:
                        case BuiltinId::Any:
                        case BuiltinId::Ord:
                            break;
                        case BuiltinId::CheckRangeStep:
                        case BuiltinId::Assert:
                            break;
                        case BuiltinId::Range:
                            throw DiagnosticError(DiagnosticKind::Internal, "range iterable reached value analysis", value.span);
                        default: {
                            if (const auto* fn = hosted_function(call->builtin)) {
                                if (call->arguments.size() != fn->arity)
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid standard call arity", value.span);
                                for (std::size_t i = 0; i < call->arguments.size(); ++i)
                                    if (function.values.at(call->arguments[i].value).type != fn->input_type(tir.types, i))
                                        throw DiagnosticError(DiagnosticKind::Internal, "invalid standard call operand", value.span);
                                const auto payload = fn->value_type(tir.types);
                                if (fn->checked_result()) {
                                    const auto& result = tir.types.get(value.type);
                                    if (result.kind != TypeKind::Enum || result.variant_sizes != std::vector<std::uint32_t>{1, 1}
                                            || result.parameters != std::vector<TypeId>{payload, tir.types.i32()})
                                        throw DiagnosticError(DiagnosticKind::Internal, "invalid standard call Result layout", value.span);
                                } else if (value.type != payload)
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid standard call result", value.span);
                                analysis.effects.may_allocate |= fn->call == HostedCall::Allocate;
                                analysis.effects.may_suspend |= fn->builtin == BuiltinId::TimeSleep || fn->builtin == BuiltinId::TimeSleepMs;
                                break;
                            }
                            if (const auto* bits = bit_function(call->builtin)) {
                                if (call->arguments.size() != bits->arity())
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR bit operation arity", value.span);
                                for (const auto arg : call->arguments)
                                    if (!tir.types.is_integer(function.values.at(arg.value).type))
                                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR bit operation operand", value.span);
                                const auto input = function.values.at(call->arguments.front().value).type;
                                if (value.type != (bits->counts() ? tir.types.i64() : input))
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR bit operation result", value.span);
                                break;
                            }
                            if (is_statistic(call->builtin)) {
                                if (call->arguments.size() != 1 || value.type != tir.types.f64())
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR statistic signature", value.span);
                                const auto& sequence = tir.types.get(function.values.at(call->arguments.front().value).type);
                                if ((sequence.kind != TypeKind::Array && sequence.kind != TypeKind::Slice && sequence.kind != TypeKind::Vec && sequence.kind != TypeKind::Storage)
                                        || !tir.types.is_numeric(sequence.parameters.at(0)))
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR statistic input", value.span);
                                analysis.effects.may_allocate |= call->builtin == BuiltinId::StatsMedian;
                                break;
                            }
                            const auto* math = math_function(call->builtin);
                            if (!math || !math->accepts(call->arguments.size()) || value.type != math->return_type(tir.types))
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR builtin signature", value.span);
                            for (const auto arg : call->arguments)
                                if (!tir.types.is_numeric(function.values.at(arg.value).type))
                                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR math operand", value.span);
                            break;
                        }
                        }
                    }
                    defined[id.value] = true;
                }
                ++position;
            }
            const auto& terminator = function.blocks[index].terminator;
            if (const auto* returned = std::get_if<TirReturn>(&terminator)) {
                if (function.mutates_receiver != returned->receiver.has_value()
                    || (returned->receiver && (function.parameters.empty()
                        || use(*returned->receiver, {}).type != function.parameters.front())))
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR receiver return", {});
                const bool returns_void = function.return_type == tir.types.void_type();
                if (returned->value.has_value() == returns_void
                    || (returned->value && use(*returned->value, {}).type != function.return_type)) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR return type", {});
                }
            } else if (const auto* branch = std::get_if<TirBranch>(&terminator)) {
                if (use(branch->condition, {}).type != tir.types.boolean()) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR branch condition", {});
                }
            }
            analysis.blocks[index].initialized_out = std::move(initialized);
            definitions[index] = std::move(defined);
        }
        for (std::size_t i = 0; i < place_count; ++i) {
            const PlaceId place{static_cast<std::uint32_t>(i)};
            auto& info = analysis.places[i];
            info.initial_value_group = group(place);
        }
        do {
            flow_changed = false;
            for (auto it = flow.order.rbegin(); it != flow.order.rend(); ++it) {
                const auto index = it->value;
                auto& facts = analysis.blocks[index];
                std::vector<bool> live_out(place_count);
                for (const auto successor : flow.successors[index]) {
                    for (std::size_t j = 0; j < place_count; ++j)
                        live_out[j] = live_out[j] || analysis.blocks[successor.value].live_in[j];
                }
                std::vector<bool> live_in(place_count);
                for (std::size_t j = 0; j < place_count; ++j)
                    live_in[j] = uses[index][j] || (live_out[j] && !writes[index][j]);
                flow_changed |= live_in != facts.live_in || live_out != facts.live_out;
                facts.live_in = std::move(live_in);
                facts.live_out = std::move(live_out);
            }
        } while (flow_changed);
        analyze_buffers(tir, function, analysis);
        analyze_resources(tir, function, analysis);
        return analysis;
    };
    // Only local facts run concurrently. Interprocedural fixed points below
    // consume a complete, deterministically ordered snapshot.
    std::size_t work = 0, largest = 0;
    unsigned independent = 0;
    for (const auto& function : tir.functions) {
        if (!options.replay.active(function.id.value)) continue;
        work += function.values.size();
        largest = std::max(largest, function.values.size());
        independent += function.values.size() >= 128;
    }
    const unsigned workers = std::max(1U, std::min({
        std::max(1U, options.max_threads), independent,
        static_cast<unsigned>(std::min<std::size_t>(work / 2048, 256)),
        static_cast<unsigned>(std::min<std::size_t>(1 + (work - largest) / 2048, 256))}));
    if (options.used_threads) *options.used_threads = workers;
    result.functions.resize(tir.functions.size());
    if (workers == 1) {
        for (std::size_t i = 0; i < tir.functions.size(); ++i)
            result.functions[i] = analyze_function(tir.functions[i]);
    } else {
        std::vector<std::size_t> order(tir.functions.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
            return tir.functions[a].values.size() > tir.functions[b].values.size();
        });
        std::atomic<std::size_t> next{};
        std::vector<std::exception_ptr> errors(tir.functions.size());
        auto run = [&] {
            for (;;) {
                const auto job = next.fetch_add(1, std::memory_order_relaxed);
                if (job >= order.size()) break;
                const auto i = order[job];
                try { result.functions[i] = analyze_function(tir.functions[i]); }
                catch (...) { errors[i] = std::current_exception(); }
            }
        };
        std::vector<std::thread> threads;
        threads.reserve(workers - 1);
        for (unsigned i = 1; i < workers; ++i) {
            try { threads.emplace_back(run); }
            catch (...) { break; } // Resource pressure: finish with fewer workers.
        }
        if (options.used_threads) *options.used_threads = static_cast<unsigned>(threads.size()) + 1;
        run();
        for (auto& thread : threads) thread.join();
        for (const auto& error : errors) if (error) std::rethrow_exception(error);
    }
    check_lock_lifetimes(tir, &result, options.replay);
    analyze_pointers(tir, result, options.replay);
    analyze_array_backings(tir, result, options.replay);
    analyze_aggregates(tir, result, options.replay);
    analyze_slices(tir, result, options.replay);
    bool changed;
    do {
        changed = false;
        for (std::size_t i = 0; i < result.functions.size(); ++i) {
            if (options.replay.find(i)) continue;
            auto& function = result.functions[i];
            for (const auto callee : function.effects.calls) {
                const auto& effects = result.functions.at(callee.value).effects;
                const auto before = function.effects;
                function.effects.may_allocate |= effects.may_allocate;
                function.effects.may_suspend |= effects.may_suspend;
                function.effects.may_spawn |= effects.may_spawn;
                changed |= before.may_allocate != function.effects.may_allocate ||
                           before.may_suspend != function.effects.may_suspend ||
                           before.may_spawn != function.effects.may_spawn;
            }
        }
    } while (changed);
    return result;
}

bool check_initialization(const TirFunction&, const FunctionMemoryPlan&);
bool check_value_definitions(const TirFunction&, const FunctionMemoryPlan&);

bool check_managed_identities(const Tir&, const MemoryPlan&, OwnershipReplay);
bool check_buffer_lifetimes(const Tir&, const MemoryPlan&, OwnershipReplay);

MemoryPlan plan_memory(const Tir& tir, const Analysis& analysis, const LocalProofCache& reuse,
                       OwnershipReplay replay) {
    MemoryPlan plan;
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& facts = analysis.functions.at(i);
        if (function.no_alloc && facts.effects.may_allocate) {
            throw DiagnosticError(DiagnosticKind::Semantic, "@no_alloc function may allocate", {});
        }
        FunctionMemoryPlan memory;
        memory.array_backings = facts.array_backings;
        memory.array_identity = facts.array_identity;
        memory.managed_identity = facts.managed_identity;
        memory.cleanups.resize(function.blocks.size());
        for (const auto& block : function.blocks) {
            std::size_t previous = 0;
            for (const auto& cleanup : block.cleanups) {
                if (cleanup.before_instruction < previous || cleanup.before_instruction > block.instructions.size())
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR cleanup position", {});
                previous = cleanup.before_instruction;
                for (const auto value : cleanup.values)
                    if (value.value >= function.values.size() || !tir.types.is_resource(function.values[value.value].type))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR cleanup value", {});
                for (const auto place : cleanup.places)
                    if (place.value >= function.places.size() || function.places[place.value].parameter
                        || !tir.types.is_resource(function.places[place.value].type))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR cleanup binding", {});
                for (const auto value : cleanup.tasks)
                    if (value.value >= function.values.size() || !std::holds_alternative<TirTaskCreate>(function.values[value.value].kind))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR task cleanup", {});
                for (const auto value : cleanup.executors)
                    if (value.value >= function.values.size() || !std::holds_alternative<TirExecutorCreate>(function.values[value.value].kind))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR executor cleanup", {});
                memory.cleanups[block.id.value].push_back(cleanup);
            }
        }
        for (const auto& block : facts.blocks) {
            memory.initialized_in.push_back(block.initialized_in);
            memory.defined_in.push_back(block.defined_in);
        }
        for (std::size_t j = 0; j < function.places.size(); ++j) {
            const auto& info = facts.places.at(j);
            if (info.escapes || (!info.aliases.empty() && !tir.types.is_resource(function.places[j].type))) {
                throw DiagnosticError(DiagnosticKind::Semantic, "cannot prove register placement", function.places[j].span);
            }
            memory.places.push_back(tir.types.is_resource(function.places[j].type) ? Placement::OwnedHeap
                : info.address_taken ? Placement::Stack : Placement::Register);
        }
        plan.functions.push_back(std::move(memory));
    }
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& memory = plan.functions[i];
        if (reuse && reuse(function, memory)) continue;
        if (!check_initialization(function, memory))
            throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the initialization certificate", {});
        if (!check_value_definitions(function, memory))
            throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the value definition certificate", {});
    }
    infer_resource_carriers(tir, plan, replay);
    if (!verify_resource_carriers(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the resource carrier certificate", {});
    infer_execution_lifetimes(tir, plan, replay);
    if (!verify_execution_lifetimes(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the execution lifetime certificate", {});
    if (!verify_array_identities(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the array identity certificate", {});
    if (!check_managed_identities(tir, plan, replay))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the managed identity certificate", {});
    infer_buffer_bounds(tir, plan, replay);
    if (!verify_buffer_bounds(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the Buffer bounds certificate", {});
    infer_buffer_lifetimes(tir, plan, replay);
    if (!check_buffer_lifetimes(tir, plan, replay))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the physical Buffer lifetime certificate", {});
    return plan;
}

}
