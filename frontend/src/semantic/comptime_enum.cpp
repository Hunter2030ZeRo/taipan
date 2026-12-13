#include "comptime_eval.hpp"
#include "taipan/semantic/generic.hpp"
#include "result.hpp"
#include <algorithm>

namespace taipan::ct {

const AstEnum* Evaluator::enumeration(const std::string& name) const {
    const auto& source = ast.generic_source() ? *ast.generic_source() : ast;
    for (const auto& declaration : source.enums())
        if (declaration.name == name) return &declaration;

    // Folding may run before GenericContext installs the standard prelude.
    // Respect user declarations that suppress its Result template.
    if (name != "Result" || structure(name)) return nullptr;
    for (const auto& proto : source.protocols()) if (proto.name == name) return nullptr;
    if (const auto* fn = function(name); fn && !fn->generics.empty()) return nullptr;
    static const auto result = standard_result();
    return &result;
}

std::optional<Value> Evaluator::enum_value(Frame& frame, const AstMemberExpr& member, const AstCallExpr* call,
                                           Span span, const AstNamedType& expected) {
    // A runtime pass can already have rewritten an ordinary function's enum
    // application to a specialized name. Use the original owner when a later
    // comptime specialization calls that same function.
    const auto* source = ast.generic_source();
    const auto& arena = source && member.object.value < source->expressions().size() ? *source : ast;
    const auto& object = arena.expr(member.object).kind;
    const auto* applied = std::get_if<AstTypeApplyExpr>(&object);
    const auto* name = std::get_if<AstNameExpr>(applied ? &arena.expr(applied->object).kind : &object);
    if (!name || lookup(frame, name->name)) return {};

    const auto owner = resolve(frame, {name->name, span});
    const auto* declaration = enumeration(owner.name);
    if (!declaration) return {};
    const auto& variants = declaration->variants;
    charge(span, variants.size());
    const auto variant = std::ranges::find(variants, member.name, &AstEnumVariant::name);
    if (variant == variants.end()) fail(span, "unknown enum variant: " + member.name);
    if ((call ? call->arguments.size() : 0) != variant->fields.size())
        fail(span, "incorrect enum payload argument count");
    if (call) for (const auto& label : call->argument_names)
        if (!label.empty()) fail(span, "enum constructors currently use positional arguments");

    // A variant has the same field typing and generic inference as a positional
    // struct constructor. Store only the active payload and its ordinal tag.
    const AstStruct payload{declaration->name, variant->fields, {}, {}, variant->span, declaration->generics};
    const AstCallExpr unit{member.object, {}};
    const auto& context = owner.arguments.empty() ? expected : owner;
    auto value = construct(frame, payload, call ? *call : unit, span, applied, context);
    value.bits = static_cast<std::uint64_t>(variant - variants.begin());
    return value;
}

Flow Evaluator::match(Frame& frame, const AstMatchStmt& stmt, Span span) {
    using Kind = AstPattern::Kind;
    auto subject = eval(frame, stmt.value);
    const auto& type = subject.type;
    const auto* declaration = enumeration(type.name);
    const bool optional = type.name == "Optional";
    if (!declaration && !optional && type.name != "bool" && type.name != "None")
        fail(ast.expr(stmt.value).span, "match currently requires enum, Optional, bool or None");
    const auto count = declaration ? declaration->variants.size() : type.name == "None" ? 1u : 2u;

    // The statement disappears after folding. Validate even the patterns that
    // do not match, and defer all arm bodies until coverage has been checked.
    std::set<std::size_t> covered;
    bool catchall = false;
    const AstMatchArm* selected = nullptr;
    for (const auto& arm : stmt.arms) {
        const auto& pattern = arm.pattern;
        charge(pattern.span, 1 + pattern.fields.size());
        if (catchall || covered.size() == count) fail(pattern.span, "unreachable match case");
        std::optional<std::size_t> tag;
        if (pattern.kind == Kind::Variant) {
            const auto owner = resolve(frame, {pattern.owner, pattern.span});
            if (!declaration || (owner.name != type.name && owner.name != GenericContext::spelling(type))
                || (!owner.arguments.empty() && GenericContext::spelling(owner) != GenericContext::spelling(type)))
                fail(pattern.span, "pattern must name a variant of the matched enum");
            const auto& variants = declaration->variants;
            charge(pattern.span, variants.size());
            const auto variant = std::ranges::find(variants, pattern.name, &AstEnumVariant::name);
            if (variant == variants.end()) fail(pattern.span, "unknown enum variant: " + pattern.name);
            if (variant->fields.size() != pattern.fields.size())
                fail(pattern.span, "incorrect pattern payload binding count");
            tag = variant - variants.begin();
        } else if (pattern.kind == Kind::None) {
            if (!optional && type.name != "None") fail(pattern.span, "None pattern requires Optional or None");
            tag = 0;
        } else if (pattern.kind == Kind::Boolean) {
            if (type.name != "bool") fail(pattern.span, "bool pattern requires bool");
            tag = pattern.boolean ? 1 : 0;
        } else catchall = true;
        if (tag && !covered.insert(*tag).second) fail(pattern.span, "duplicate match case");

        std::set<std::string> names;
        auto check_binding = [&](const std::string& name) {
            if (name != "_" && (lookup(frame, name) || !names.insert(name).second))
                fail(pattern.span, "duplicate local: " + name);
        };
        for (const auto& field : pattern.fields) check_binding(field);
        if (pattern.kind == Kind::Binding) check_binding(pattern.name);
        if (!selected && (!tag || *tag == subject.bits)) selected = &arm;
    }
    if (!selected || (!catchall && covered.size() != count))
        fail(span, "non-exhaustive match: cover every variant or add case _");

    const auto& pattern = selected->pattern;
    const bool present = optional && pattern.kind == Kind::Binding && covered.contains(0);
    // A failed try can also leave this arm. Unwind only its pattern bindings,
    // retaining writes made to the enclosing function (including self).
    struct ArmScope {
        Scope& locals;
        const AstPattern& pattern;
        Binding* narrowed{};
        ~ArmScope() {
            for (const auto& name : pattern.fields) if (name != "_") locals.erase(name);
            if (pattern.kind == Kind::Binding && pattern.name != "_") locals.erase(pattern.name);
            if (narrowed) narrowed->narrowed = false;
        }
    } scope{frame.locals, pattern};
    if (optional && (present || pattern.kind == Kind::None))
        scope.narrowed = narrow_optional(frame, stmt.value);
    auto bind = [&](const std::string& name, Value& value) {
        if (name != "_") frame.locals.emplace(name, Binding{std::move(value)});
    };
    for (std::size_t i = 0; i < pattern.fields.size(); ++i) bind(pattern.fields[i], subject.fields.at(i));
    if (pattern.kind == Kind::Binding) bind(pattern.name, present ? subject.fields.at(0) : subject);
    return block(frame, selected->body);
}

} // namespace taipan::ct
