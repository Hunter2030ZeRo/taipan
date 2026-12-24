#include "comptime_eval.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/types.hpp"
#include <algorithm>

namespace taipan::ct {

// The supported x86-64, AArch64 and RV64 ABIs agree on the plain Taipan
// layouts below. Never use the host C++ ABI or load a target library here.
std::pair<std::uint64_t, std::uint64_t> Evaluator::layout(Frame& frame, AstNamedType type) {
    using Layout = std::pair<std::uint64_t, std::uint64_t>;
    static const TypeStore types;
    constexpr std::uint64_t limit = INT64_MAX;
    const auto pointer = types.integer_width(types.usize()) / 8;
    std::map<std::string, Layout> known;
    std::set<std::string> active;
    const auto visit = [&](auto&& self, AstNamedType node, unsigned depth) -> Layout {
        charge(node.span);
        if (depth >= 128) fail(node.span, "type layout nesting limit exceeded");
        if (!node.value_type.empty() || node.value_expr)
            fail(node.span, "core.mem layout query requires a concrete type");
        for (std::size_t n = 0; node.arguments.empty(); ++n) {
            const auto alias = std::ranges::find(ast.foreign_types, node.name, &AstForeignAlias::name);
            if (alias == ast.foreign_types.end()) break;
            if (n >= ast.foreign_types.size()) fail(node.span, "recursive foreign type alias");
            if (alias->type.empty() && node.pointers && !depth) return {pointer, pointer};
            node.name = alias->type;
            while (node.name.ends_with('*')) { node.name.pop_back(); ++node.pointers; }
        }
        const auto& name = node.name;
        const bool indirect = node.pointers != 0;
        if (indirect && depth) fail(node.span, "pointer fields and array elements are not plain data");
        auto result = [&](std::uint64_t size, std::uint64_t alignment) -> Layout {
            return indirect ? Layout{pointer, pointer} : Layout{size, alignment};
        };
        if (node.arguments.empty()) {
            if (const auto id = types.named_integer(name)) {
                const auto bytes = types.integer_width(*id) / 8;
                return result(bytes, bytes);
            }
            if (name == "bool") return result(1, 1);
            if (name == "char" || name == "f32") return result(4, 4);
            if (name == "f64") return result(8, 8);
        }
        if (name == "Array" && node.arguments.size() == 1 && node.array_length) {
            const auto [size, alignment] = self(self, node.arguments.front(), depth + 1);
            if (size && *node.array_length > limit / size)
                fail(node.span, "array object exceeds native addressable size");
            return result(*node.array_length * size, alignment);
        }

        const auto* record = structure(name);
        const auto& enums = (ast.generic_source() ? *ast.generic_source() : ast).enums();
        const auto sum = indirect ? std::ranges::find(enums, name, &AstEnum::name) : enums.end();
        // A pointer has a known layout even when the pointee is a sum type.
        // Check its payloads for managed resources without laying out a tag.
        if (indirect && !record && sum == enums.end()
            && ((name == "Optional" && node.arguments.size() == 1) || (name == "Result" && node.arguments.size() == 2))) {
            for (const auto& arg : node.arguments)
                if (arg.name != "None" || arg.pointers) self(self, arg, depth + 1);
            return {pointer, pointer};
        }
        if ((!record && sum == enums.end())
            || (record && std::ranges::any_of(record->attributes, [](const auto& a) { return a.name == "resource"; })))
            fail(node.span, "core.mem layout requires plain data or a pointer, got " + name);
        const auto& parameters = record ? record->generics : sum->generics;
        if (parameters.size() != node.arguments.size())
            fail(node.span, "incorrect generic argument count for " + name);
        const auto key = GenericContext::spelling(node);
        if (const auto found = known.find(key); found != known.end()) return found->second;
        // Charge expanding specializations as well as checking exact cycles.
        charge(node.span, key.size());
        if (!active.insert(key).second) fail(node.span, "recursive value struct layout: " + key);

        Frame fields;
        fields.parameters.emplace("Self", node);
        for (std::size_t i = 0; i < node.arguments.size(); ++i) {
            const auto& formal = parameters[i];
            const auto& actual = node.arguments[i];
            if (formal.comptime != !actual.value_type.empty())
                fail(actual.span, "incorrect generic argument kind for " + formal.name);
            fields.parameters.emplace(formal.name, actual);
            if (formal.comptime) fields.locals.emplace(formal.name, Binding{parameter(actual), true});
        }
        if (!record) {
            for (const auto& variant : sum->variants)
                for (const auto& field : variant.fields) {
                    const auto target = resolve(fields, field.type);
                    if (name != "Result" || target.name != "None") self(self, target, depth + 1);
                }
            active.erase(key);
            return {pointer, pointer};
        }
        std::uint64_t size = 0, alignment = 1;
        auto add = [&](std::uint64_t bytes) {
            if (bytes > limit - size) fail(node.span, "struct exceeds native addressable size");
            size += bytes;
        };
        auto pad = [&](std::uint64_t boundary) {
            const auto used = size % boundary;
            if (used) add(boundary - used);
        };
        for (const auto& field : record->fields) {
            const auto [bytes, align] = self(self, resolve(fields, field.type), depth + 1);
            pad(align);
            add(bytes);
            alignment = std::max(alignment, align);
        }
        pad(alignment);
        active.erase(key);
        return known.emplace(key, result(size, alignment)).first->second;
    };
    const auto subject = resolve(frame, std::move(type));
    const auto result = visit(visit, subject, 0);
    checks.comptime_layouts.try_emplace(GenericContext::spelling(subject), subject);
    return result;
}

} // namespace taipan::ct
