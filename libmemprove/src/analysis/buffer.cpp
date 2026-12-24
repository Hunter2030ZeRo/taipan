#include "analysis/memory.hpp"
#include "permission_rules.hpp"

#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include "taipan/support/diagnostic.hpp"

namespace taipan {
namespace {
using Origins = std::set<std::size_t>;
struct State {
    std::vector<Origins> places;
    std::vector<bool> readonly;
    std::vector<Origins> aliases;
    bool operator==(const State&) const = default;
};
struct Live {
    std::vector<bool> places;
    std::vector<bool> values;
    bool operator==(const Live&) const = default;
};
std::vector<ValueId> operands(const TirValue& value) {
    if (const auto* join = std::get_if<TirTaskJoin>(&value.kind)) return {join->task};
    if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
        auto result = task->arguments; result.push_back(task->executor); return result;
    }
    if (const auto* executor = std::get_if<TirExecutorCreate>(&value.kind))
        return executor->workers ? std::vector<ValueId>{*executor->workers} : std::vector<ValueId>{};
    if (const auto* binary = std::get_if<TirBinary>(&value.kind)) return {binary->lhs, binary->rhs};
    if (const auto* unary = std::get_if<TirNegate>(&value.kind)) return {unary->operand};
    if (const auto* unary = std::get_if<TirBitNot>(&value.kind)) return {unary->operand};
    if (const auto* load = std::get_if<TirLoad>(&value.kind)) return {load->pointer};
    if (const auto* array = std::get_if<TirArray>(&value.kind)) return array->elements;
    if (const auto* index = std::get_if<TirArrayIndex>(&value.kind)) return {index->object, index->index};
    if (const auto* update = std::get_if<TirArrayUpdate>(&value.kind)) return {update->object, update->index, update->value};
    if (const auto* slice = std::get_if<TirSlice>(&value.kind)) {
        std::vector<ValueId> result{slice->object};
        result.insert(result.end(), slice->indices.begin(), slice->indices.end());
        for (const auto part : {slice->start, slice->stop, slice->step}) if (part) result.push_back(*part);
        return result;
    }
    if (const auto* index = std::get_if<TirSliceIndex>(&value.kind)) return {index->object, index->index};
    if (const auto* call = std::get_if<TirCall>(&value.kind)) return call->arguments;
    if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
        // The acquisition passed to unlock is a lifetime token, not a reader.
        if (call->builtin == BuiltinId::SyncUnlock) return {call->arguments.at(0)};
        return call->arguments;
    }
    if (const auto* construct = std::get_if<TirConstruct>(&value.kind)) return construct->arguments;
    if (const auto* construct = std::get_if<TirEnumConstruct>(&value.kind)) return construct->arguments;
    if (const auto* tag = std::get_if<TirTag>(&value.kind)) return {tag->object};
    if (const auto* field = std::get_if<TirEnumField>(&value.kind)) return {field->object};
    if (const auto* field = std::get_if<TirField>(&value.kind)) return {field->object};
    if (const auto* update = std::get_if<TirUpdateField>(&value.kind)) return {update->object, update->value};
    if (const auto* receiver = std::get_if<TirReceiver>(&value.kind)) return {receiver->call};
    return {};
}
// Definite initialized-prefix facts for fresh handles in a straight-line
// region. Unknown origins, calls and CFG edges drop precision. These facts
// improve diagnostics only: every dynamic operation remains checked.
struct PrefixFacts {
    struct Prefix {
        std::uint64_t length{};
        std::optional<std::uint64_t> capacity;
    };
    std::map<std::size_t, Prefix> fresh;

    void observe(const TirFunction& f, const TypeStore& types, const std::vector<Origins>& origins,
                 ValueId id, const TirBuiltinCall& op) {
        const auto& value = f.values[id.value];
        const auto& args = op.arguments;
        auto capacity = [&](ValueId arg) -> std::optional<std::uint64_t> {
            const auto& count = f.values.at(arg.value);
            if (const auto* literal = std::get_if<TirInteger>(&count.kind)) {
                if (literal->value > INT64_MAX)
                    throw DiagnosticError(DiagnosticKind::Semantic, "Storage capacity cannot be negative", count.span);
                return literal->value;
            }
            if (const auto* neg = std::get_if<TirNegate>(&count.kind)) {
                const auto* n = std::get_if<TirInteger>(&f.values.at(neg->operand.value).kind);
                if (n && n->value) throw DiagnosticError(DiagnosticKind::Semantic, "Storage capacity cannot be negative", count.span);
            }
            return {};
        };
        if (op.builtin == BuiltinId::VecCreate && types.is_element_storage(value.type)) {
            fresh[id.value] = {0, args.empty() ? std::optional<std::uint64_t>{0} : capacity(args.front())};
            return;
        }
        const auto requested = op.builtin == BuiltinId::StorageReallocate ? capacity(args.back()) : std::nullopt;
        if (fresh.empty() || args.empty()) return;
        const auto& roots = origins.at(args.front().value);
        auto found = roots.size() == 1 ? fresh.find(*roots.begin()) : fresh.end();
        if (found == fresh.end()) {
            if (writes_storage(op.builtin)) fresh.clear();
            return;
        }
        auto& prefix = found->second;
        switch (op.builtin) {
        case BuiltinId::StorageReallocate:
            if (args.size() != 2) break; // Nested changes do not resize the outer allocation.
            if (requested && *requested < prefix.length)
                throw DiagnosticError(DiagnosticKind::Semantic, "Storage capacity below initialized length", value.span);
            prefix.capacity = requested;
            break;
        case BuiltinId::StorageInitialize:
            if (args.size() != 2) break;
            if (prefix.capacity && prefix.length >= *prefix.capacity)
                throw DiagnosticError(DiagnosticKind::Semantic, "no uninitialized Storage slot; reallocate before initialize", value.span);
            ++prefix.length;
            break;
        case BuiltinId::VecPop:
            if (args.size() != 1) break;
            if (!prefix.length) throw DiagnosticError(DiagnosticKind::Semantic, "cannot take from empty Storage", value.span);
            --prefix.length;
            break;
        case BuiltinId::StorageRelease:
            if (args.size() == 1) prefix = {0, 0};
            break;
        case BuiltinId::VecRead: case BuiltinId::VecWrite: {
            const auto& index = f.values.at(args.at(1).value);
            const auto* literal = std::get_if<TirInteger>(&index.kind);
            if (!prefix.length || (literal && index.type == types.i64()
                && (std::bit_cast<std::int64_t>(literal->value) < -static_cast<std::int64_t>(prefix.length)
                    || std::bit_cast<std::int64_t>(literal->value) >= static_cast<std::int64_t>(prefix.length))))
                throw DiagnosticError(DiagnosticKind::Semantic, "Storage index outside the initialized prefix", index.span);
            break;
        }
        default: break;
        }
    }
};

void fresh(State& state, std::size_t destination) {
    const auto previous = state.aliases[destination];
    for (const auto other : previous) state.aliases[other].erase(destination);
    state.aliases[destination] = {destination};
}
void reference(State& state, std::size_t destination, std::size_t source) {
    if (destination == source) return;
    const auto links = state.aliases[source];
    fresh(state, destination);
    for (const auto other : links) {
        state.aliases[destination].insert(other);
        state.aliases[other].insert(destination);
    }
}
void carrier(State& state, const TirFunction& function, const TirInstruction& instruction, const TypeStore& types) {
    if (std::holds_alternative<TirStore>(instruction)) return;
    if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
        if (types.is_storage(function.places[assign->place.value].type))
            reference(state, assign->place.value, function.places.size() + assign->value.value);
    } else {
        const auto id = std::get<ValueId>(instruction);
        const auto& value = function.values[id.value];
        if (!types.is_storage(value.type)) return;
        const auto destination = function.places.size() + id.value;
        if (const auto* read = std::get_if<TirRead>(&value.kind)) reference(state, destination, read->place.value);
        else fresh(state, destination);
    }
}
}

void analyze_buffers(const Tir& tir, const TirFunction& function, FunctionAnalysis& analysis) {
    const auto buffer = tir.types.buffer();
    const auto pc = function.places.size(), vc = function.values.size(), bc = function.blocks.size();
    if (!tir.types.is_storage(function.return_type)
        && std::none_of(function.values.begin(), function.values.end(), [&](const auto& v) {
            const auto* call = std::get_if<TirBuiltinCall>(&v.kind);
            return tir.types.is_storage(v.type) || (call && (call->builtin == BuiltinId::StringJoin || call->builtin == BuiltinId::BufferCreate || call->builtin == BuiltinId::BufferRead
                || call->builtin == BuiltinId::BufferWrite || call->builtin == BuiltinId::BufferLength));
        })
        && std::none_of(function.places.begin(), function.places.end(), [&](const auto& p) { return tir.types.is_storage(p.type); })) return;
    const auto flow = analyze_control_flow(function);
    const State empty{std::vector<Origins>(pc), std::vector<bool>(pc), std::vector<Origins>(pc + vc)};
    auto entry = empty;
    for (std::size_t i = 0; i < pc; ++i) {
        const auto& place = function.places[i];
        if (!tir.types.is_storage(place.type) || !place.parameter) continue;
        if (function.parameter_access.size() != function.parameters.size())
            throw DiagnosticError(DiagnosticKind::Internal, "missing Buffer parameter access contract", place.span);
        entry.places[i].insert(vc + *place.parameter);
        entry.readonly[i] = function.parameter_access.at(*place.parameter) != AccessMode::InOut;
        entry.aliases[i].insert(i);
    }
    for (std::size_t i = 0; i < pc; ++i) for (std::size_t j = 0; j < pc; ++j)
        if (tir.types.is_storage(function.places[i].type) && function.places[i].parameter && entry.readonly[i]
            && tir.types.is_storage(function.places[j].type) && function.places[j].parameter && entry.readonly[j])
            entry.aliases[i].insert(j);
    std::vector<State> incoming(bc, empty), outgoing(bc, empty);
    std::vector<Origins> values(vc);
    std::vector<bool> readonly(vc);
    bool changed;
    auto transfer = [&](BlockId block, State state, bool record) {
        for (const auto& instruction : function.blocks[block.value].instructions) {
            if (std::holds_alternative<TirStore>(instruction)) continue;
            carrier(state, function, instruction, tir.types);
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (!tir.types.is_storage(function.places.at(assign->place.value).type)) continue;
                const auto* read = std::get_if<TirRead>(&function.values.at(assign->value.value).kind);
                const bool same = read && read->place == assign->place;
                state.places[assign->place.value] = values.at(assign->value.value);
                if (!same) state.readonly[assign->place.value] = read != nullptr;
                if (record && read && !same) {
                    auto& aliases = analysis.places[assign->place.value].aliases;
                    if (std::find(aliases.begin(), aliases.end(), read->place) == aliases.end()) aliases.push_back(read->place);
                }
            } else {
                const auto id = std::get<ValueId>(instruction);
                const auto& value = function.values.at(id.value);
                if (!tir.types.is_storage(value.type)) continue;
                Origins origin;
                bool borrowed = false;
                if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    origin = state.places.at(read->place.value);
                    borrowed = state.readonly.at(read->place.value);
                } else if (acquires_vector_result(tir.types, value)) origin.insert(id.value);
                else if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind); call
                    && (storage_action(call->builtin) == StorageAction::Create || call->builtin == BuiltinId::BoxGet
                        || call->builtin == BuiltinId::SyncCreate || call->builtin == BuiltinId::SyncReplace
                        || call->builtin == BuiltinId::SyncWrite
                        || call->builtin == BuiltinId::SyncRead)) {
                    origin.insert(id.value);
                    borrowed = call->builtin == BuiltinId::SyncRead;
                }
                else if (std::holds_alternative<TirCall>(value.kind)) origin.insert(id.value);
                else if (std::holds_alternative<TirField>(value.kind) || std::holds_alternative<TirEnumField>(value.kind)
                         || std::holds_alternative<TirArrayIndex>(value.kind)) origin.insert(id.value);
                else throw DiagnosticError(DiagnosticKind::Internal, "invalid Buffer value producer", value.span);
                changed |= values[id.value] != origin || readonly[id.value] != borrowed;
                values[id.value] = std::move(origin);
                readonly[id.value] = borrowed;
            }
        }
        return state;
    };
    do {
        changed = false;
        for (const auto block : flow.order) {
            auto state = block == function.entry ? entry : empty;
            if (block != function.entry) for (const auto predecessor : flow.predecessors[block.value]) {
                for (std::size_t i = 0; i < pc; ++i) {
                    state.places[i].insert(outgoing[predecessor.value].places[i].begin(), outgoing[predecessor.value].places[i].end());
                    state.readonly[i] = state.readonly[i] || outgoing[predecessor.value].readonly[i];
                }
                for (std::size_t i = 0; i < pc + vc; ++i)
                    state.aliases[i].insert(outgoing[predecessor.value].aliases[i].begin(), outgoing[predecessor.value].aliases[i].end());
            }
            incoming[block.value] = state;
            state = transfer(block, std::move(state), false);
            changed |= state != outgoing[block.value];
            outgoing[block.value] = std::move(state);
        }
    } while (changed);
    const Live dead{std::vector<bool>(pc), std::vector<bool>(vc)};
    std::vector<Live> live_in(bc, dead), live_out(bc, dead);
    std::vector<std::vector<Live>> after(bc);
    auto backwards = [&](BlockId block, Live live, bool record) {
        const auto& source = function.blocks[block.value];
        if (const auto* returned = std::get_if<TirReturn>(&source.terminator)) {
            if (returned->value) live.values[returned->value->value] = true;
            if (returned->receiver) live.values[returned->receiver->value] = true;
        } else if (const auto* branch = std::get_if<TirBranch>(&source.terminator)) live.values[branch->condition.value] = true;
        if (record) after[block.value].resize(source.instructions.size());
        for (std::size_t index = source.instructions.size(); index-- > 0;) {
            if (record) after[block.value][index] = live;
            const auto& instruction = source.instructions[index];
            if (const auto* store = std::get_if<TirStore>(&instruction)) {
                live.values[store->pointer.value] = true;
                live.values[store->value.value] = true;
            } else if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                live.places[assign->place.value] = false;
                live.values[assign->value.value] = true;
            } else {
                const auto id = std::get<ValueId>(instruction);
                live.values[id.value] = false;
                const auto& value = function.values[id.value];
                if (const auto* read = std::get_if<TirRead>(&value.kind)) live.places[read->place.value] = true;
                for (const auto operand : operands(value)) live.values[operand.value] = true;
            }
        }
        return live;
    };
    do {
        changed = false;
        for (auto it = flow.order.rbegin(); it != flow.order.rend(); ++it) {
            auto live = dead;
            for (const auto successor : flow.successors[it->value]) {
                for (std::size_t i = 0; i < pc; ++i) live.places[i] = live.places[i] || live_in[successor.value].places[i];
                for (std::size_t i = 0; i < vc; ++i) live.values[i] = live.values[i] || live_in[successor.value].values[i];
            }
            live_out[it->value] = live;
            live = backwards(*it, std::move(live), false);
            changed |= live != live_in[it->value];
            live_in[it->value] = std::move(live);
        }
    } while (changed);
    for (const auto block : flow.order) {
        (void)backwards(block, live_out[block.value], true);
        PrefixFacts prefixes;
        auto state = incoming[block.value];
        const auto& source = function.blocks[block.value];
        for (std::size_t index = 0; index < source.instructions.size(); ++index) {
            const auto& instruction = source.instructions[index];
            if (std::holds_alternative<TirStore>(instruction)) continue;
            carrier(state, function, instruction, tir.types);
            if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                if (tir.types.is_storage(function.places.at(assign->place.value).type)) {
                    const auto* read = std::get_if<TirRead>(&function.values.at(assign->value.value).kind);
                    state.places[assign->place.value] = values.at(assign->value.value);
                    if (!read || read->place != assign->place) state.readonly[assign->place.value] = read != nullptr;
                }
                continue;
            }
            const auto id = std::get<ValueId>(instruction);
            const auto& value = function.values[id.value];
            std::vector<ValueId> arguments;
            std::vector<bool> writes;
            if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
                arguments = call->arguments;
                writes.resize(arguments.size());
                switch (call->builtin) {
                case BuiltinId::StringJoin:
                case BuiltinId::StringSplit:
                case BuiltinId::StringRSplit:
                case BuiltinId::StringSplitLines: {
                    const auto arg = [&](std::size_t i) { return function.values.at(arguments.at(i).value).type; };
                    const auto text_sequence = [&](TypeId type, bool allow_slice = false) {
                        const auto& shape = tir.types.get(type);
                        return (tir.types.is_vec(type) || (allow_slice && shape.kind == TypeKind::Slice))
                            && shape.parameters.front() == tir.types.string();
                    };
                    const bool join = call->builtin == BuiltinId::StringJoin;
                    bool valid = !arguments.empty() && arg(0) == tir.types.string();
                    if (join) valid &= arguments.size() == 2 && text_sequence(arg(1), true) && value.type == tir.types.string();
                    else if (call->builtin == BuiltinId::StringSplitLines)
                        valid &= text_sequence(value.type) && (arguments.size() == 1 || (arguments.size() == 2 && arg(1) == tir.types.boolean()));
                    else {
                        valid &= text_sequence(value.type) && arguments.size() <= 3;
                        bool separator = false, limit = false;
                        for (std::size_t i = 1; i < arguments.size(); ++i) {
                            if (!separator && (arg(i) == tir.types.string() || arg(i) == tir.types.none())) separator = true;
                            else if (!limit && arg(i) == tir.types.i64()) limit = true;
                            else valid = false;
                        }
                    }
                    if (!valid) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR string vector operation", value.span);
                    break;
                }
                case BuiltinId::BoxCreate:
                case BuiltinId::BoxGet:
                case BuiltinId::BoxSet: {
                    const bool create = call->builtin == BuiltinId::BoxCreate;
                    const bool write = call->builtin == BuiltinId::BoxSet;
                    const auto arg = [&](std::size_t i) { return function.values.at(arguments.at(i).value).type; };
                    if (arguments.size() != (write ? 2u : 1u) || !tir.types.is_box(create ? value.type : arg(0)))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Box operation", value.span);
                    const auto element = tir.types.get(create ? value.type : arg(0)).parameters.front();
                    if (write && tir.types.is_resource(element))
                        throw DiagnosticError(DiagnosticKind::Semantic, "replace the owning Box instead of writing through a managed borrow", value.span);
                    if (!tir.types.is_box_payload(element) || (create ? arg(0) != element :
                        write ? (arg(1) != element || value.type != tir.types.void_type()) : value.type != element))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Box element", value.span);
                    break;
                }
                case BuiltinId::CollectionCreate:
                    if (!arguments.empty() || !tir.types.is_collection(value.type))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR collection constructor", value.span);
                    break;
                case BuiltinId::CollectionContains: case BuiltinId::CollectionRemove:
                case BuiltinId::CollectionLength: case BuiltinId::SetAdd:
                case BuiltinId::MapWrite: case BuiltinId::MapGet: case BuiltinId::MapRead: {
                    const auto op = call->builtin;
                    const auto arg = [&](std::size_t i) { return function.values.at(arguments.at(i).value).type; };
                    const auto arity = op == BuiltinId::CollectionLength ? 1u : op == BuiltinId::MapWrite ? 3u : 2u;
                    if (arguments.size() != arity || !tir.types.is_collection(arg(0)))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR collection access", value.span);
                    const auto& shape = tir.types.get(arg(0));
                    const auto element = shape.parameters.back();
                    bool valid = arity == 1 || arg(1) == shape.parameters.front();
                    if (op == BuiltinId::MapWrite || op == BuiltinId::MapRead || op == BuiltinId::MapGet)
                        valid &= shape.kind == TypeKind::HashMap;
                    if (op == BuiltinId::MapWrite) valid &= arg(2) == element;
                    if (op == BuiltinId::SetAdd) valid &= shape.kind == TypeKind::Set;
                    if (op == BuiltinId::MapGet) {
                        const auto& result = tir.types.get(value.type);
                        valid &= result.kind == TypeKind::Optional && result.parameters == std::vector<TypeId>{element};
                    } else valid &= value.type == (op == BuiltinId::MapRead ? element :
                        op == BuiltinId::MapWrite || op == BuiltinId::SetAdd ? tir.types.void_type() :
                        arity == 1 ? tir.types.i64() : tir.types.boolean());
                    if (!valid) throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR collection operands", value.span);
                    break;
                }
                case BuiltinId::VecCreate:
                    if (!tir.types.is_vec(value.type) || (!arguments.empty()
                        && (!tir.types.is_element_storage(value.type) || arguments.size() != 1
                            || function.values.at(arguments.front().value).type != tir.types.i64())))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec construction", value.span);
                    break;
                case BuiltinId::StorageCapacity:
                case BuiltinId::StorageReallocate:
                case BuiltinId::StorageInitialize:
                case BuiltinId::StorageRelease:
                case BuiltinId::VecAppend:
                case BuiltinId::VecPop:
                case BuiltinId::VecRead:
                case BuiltinId::VecWrite:
                case BuiltinId::VecLength: {
                    const auto op = call->builtin;
                    const bool indexed = op == BuiltinId::VecRead || op == BuiltinId::VecWrite;
                    const bool input = storage_action(op) == StorageAction::StoreElement;
                    const bool resize = op == BuiltinId::StorageReallocate;
                    const auto arg = [&](std::size_t i) { return function.values.at(arguments.at(i).value).type; };
                    if (arguments.size() < 1u + indexed + input + resize || !tir.types.is_vec(arg(0)))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec operation", value.span);
                    const auto end = arguments.size() - input - resize;
                    auto owner = arg(0);
                    auto element = tir.types.get(owner).parameters.front();
                    for (std::size_t i = 1; i < end; ++i) {
                        if (!tir.types.is_integer(arg(i)))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec index", value.span);
                        if (indexed && i + 1 == end) break;
                        if (!tir.types.is_vec(element))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec path", value.span);
                        owner = element;
                        element = tir.types.get(owner).parameters.front();
                    }
                    const bool storage = tir.types.is_element_storage(owner);
                    if ((op == BuiltinId::VecAppend && storage)
                        || ((resize || op == BuiltinId::StorageInitialize || op == BuiltinId::StorageCapacity
                             || op == BuiltinId::StorageRelease) && !storage)
                        || (resize && arg(end) != tir.types.i64()))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR storage contract", value.span);
                    const auto result = input || resize || op == BuiltinId::StorageRelease ? tir.types.void_type()
                        : op == BuiltinId::VecLength || op == BuiltinId::StorageCapacity ? tir.types.i64() : element;
                    // A folded Vec[str] initializer appends static UTF-8 bytes.
                    // Only a literal may use the non-owning representation.
                    const bool literal = op == BuiltinId::VecAppend && element == tir.types.string()
                        && arg(end) == tir.types.string_literal()
                        && std::holds_alternative<TirStringLiteral>(function.values.at(arguments[end].value).kind);
                    if (value.type != result || (input && arg(end) != element && !literal))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Vec element or index", value.span);
                    break;
                }
                case BuiltinId::BufferCreate: {
                    if ((arguments.size() != 1 && arguments.size() != 2)
                        || function.values.at(arguments[0].value).type != tir.types.i64() || value.type != buffer)
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Buffer construction", value.span);
                    if (arguments.size() == 2) {
                        // A folded Buffer carries raw bytes, including embedded
                        // zeros. The copy must exactly match the allocation.
                        const auto* size = std::get_if<TirInteger>(&function.values.at(arguments[0].value).kind);
                        const auto& source = function.values.at(arguments[1].value);
                        const auto* bytes = std::get_if<TirStringLiteral>(&source.kind);
                        if (!size || !bytes || source.type != tir.types.string_literal()
                            || size->value > INT64_MAX || size->value != bytes->value.size())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Buffer initializer", value.span);
                    }
                    break;
                }
                case BuiltinId::BufferRead:
                case BuiltinId::BufferWrite:
                case BuiltinId::BufferLength: {
                    const bool write = call->builtin == BuiltinId::BufferWrite;
                    const auto count = write ? 3U : call->builtin == BuiltinId::BufferRead ? 2U : 1U;
                    const auto result = write ? tir.types.void_type() : count == 2 ? tir.types.u32() : tir.types.i64();
                    if (arguments.size() != count || value.type != result || function.values.at(arguments[0].value).type != buffer
                        || (count > 1 && function.values.at(arguments[1].value).type != tir.types.i64())
                        || (write && function.values.at(arguments[2].value).type != tir.types.u32()))
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR Buffer access", value.span);
                    break;
                }
                default: break;
                }
                if (writes_storage(call->builtin)) writes.at(0) = true;
                prefixes.observe(function, tir.types, values, id, *call);
            } else if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                prefixes.fresh.clear();
                arguments = call->arguments;
                const auto& callee = tir.functions.at(call->function.value);
                writes.resize(arguments.size());
                for (std::size_t i = 0; i < arguments.size(); ++i)
                    if (tir.types.is_storage(callee.parameters.at(i))) {
                        if (callee.parameter_access.size() != callee.parameters.size())
                            throw DiagnosticError(DiagnosticKind::Internal, "missing Buffer call access contract", value.span);
                        writes[i] = callee.parameter_access[i] == AccessMode::InOut;
                    }
            }
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (!writes[i]) continue;
                const auto target = arguments[i];
                const bool read_only = readonly.at(target.value);
                const auto* root = std::get_if<TirRead>(&function.values[target.value].kind);
                // The inferred alias/liveness facts are conservative. The
                // Lean-derived permission table authorizes the write only if
                // the target is writable and no other live carrier overlaps.
                bool overlap = false;
                for (std::size_t j = 0; j < arguments.size(); ++j)
                    if (i != j && tir.types.is_storage(function.values[arguments[j].value].type) && state.aliases[pc + target.value].contains(pc + arguments[j].value)) overlap = true;
                const auto& live = after[block.value][index];
                for (std::size_t j = 0; j < pc && !overlap; ++j)
                    if (live.places[j] && (!root || root->place.value != j) && state.aliases[pc + target.value].contains(j)) overlap = true;
                for (std::size_t j = 0; j < vc && !overlap; ++j)
                    if (live.values[j] && j != target.value && tir.types.is_storage(function.values[j].type) && state.aliases[pc + target.value].contains(pc + j)) overlap = true;
                if (!permission_rules::writes[read_only][overlap]) {
                    const auto name = std::string(tir.types.name(function.values[target.value].type));
                    throw DiagnosticError(DiagnosticKind::Semantic, read_only
                        ? "cannot mutate a read-only " + name + " binding"
                        : name + " mutation conflicts with a live read reference", value.span);
                }
                if (root) analysis.places.at(root->place.value).mutability = BindingMutability::Mutable;
                ++analysis.buffer_writes_checked;
            }
        }
        // Managed return dependencies are solved across all aggregate fields.
        (void)transfer(block, incoming[block.value], true);
    }
}

}
