#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {

bool Semantic::is_result(TypeId type) const {
    const auto found = enum_types_.find(type);
    return generics_ && found != enum_types_.end() && generics_->is_result(found->second);
}

void Semantic::enum_layout(TypeId type, std::map<TypeId, unsigned>& state,
                           const std::function<void(AstStructId)>& layout_struct, Span span) {
    const auto kind = model_.types.get(type).kind;
    if (kind == TypeKind::Struct) { layout_struct(struct_types_.at(type)); return; }
    if (kind == TypeKind::Box || model_.types.is_lock(type)) {
        // The payload may be a forward-declared struct at resolve_type().
        const auto element = model_.types.get(type).parameters.front();
        enum_layout(element, state, layout_struct, span);
        if (kind == TypeKind::Box && !model_.types.is_plain_data(element))
            throw DiagnosticError(DiagnosticKind::Semantic, "Box requires a plain data element type", span);
        if (model_.types.is_lock(type) && !model_.types.is_lock_payload(element))
            throw DiagnosticError(DiagnosticKind::Semantic, "lock requires plain data, Buffer, Vec or Box", span);
        return;
    }
    if (kind == TypeKind::Vec) {
        const auto element = model_.types.get(type).parameters.front();
        enum_layout(element, state, layout_struct, span);
        if (element != model_.types.string() && !model_.types.is_owned_storage(element) && !model_.types.is_copy_value(element))
            throw DiagnosticError(DiagnosticKind::Semantic, "Vec elements containing managed fields are not supported", span);
        return;
    }
    if (kind == TypeKind::Optional || kind == TypeKind::Array) {
        const auto element = model_.types.get(type).parameters.front();
        enum_layout(element, state, layout_struct, span);
        if (kind == TypeKind::Array) array_element_type(element, span);
        if (kind == TypeKind::Optional && model_.types.has_mutable_resource(element))
            throw DiagnosticError(DiagnosticKind::Semantic, "resource in Optional awaits aggregate ownership contracts", span);
        return;
    }
    if (kind != TypeKind::Enum || state[type] == 2) return;
    const auto id = enum_types_.at(type);
    const bool standard_result = is_result(type);
    const auto& source = ast_.enums().at(id.value);
    if (state[type] == 1)
        throw DiagnosticError(DiagnosticKind::Semantic, "recursive value enum layout: " + source.name, source.span);
    state[type] = 1;
    const auto saved_self = self_type_;
    self_type_.reset();
    if (source.variants.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, "enum requires at least one variant", source.span);
    std::set<std::string> names;
    std::vector<TypeId> fields;
    std::vector<std::uint32_t> sizes;
    std::vector<EnumVariantInfo> variants;
    for (const auto& variant : source.variants) {
        if (!names.insert(variant.name).second)
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate enum variant: " + variant.name, variant.span);
        EnumVariantInfo info{variant.name, {}};
        std::set<std::string> field_names;
        for (const auto& field : variant.fields) {
            if (!field_names.insert(field.name).second)
                throw DiagnosticError(DiagnosticKind::Semantic, "duplicate enum field: " + field.name, field.span);
            // Result[None, E] carries the None value, not a void expression.
            const auto field_type = standard_result && field.type.name == "None"
                && field.type.arguments.empty() && !field.type.pointers ? model_.types.none() : resolve_type(field.type);
            if (model_.types.get(field_type).resource)
                throw DiagnosticError(DiagnosticKind::Semantic, "resource enum payload awaits aggregate ownership contracts", field.span);
            enum_layout(field_type, state, layout_struct, field.type.span);
            if (model_.types.get(field_type).kind == TypeKind::Struct && model_.types.has_mutable_resource(field_type))
                throw DiagnosticError(DiagnosticKind::Semantic, "resource enum payload awaits aggregate ownership contracts", field.span);
            if (model_.types.get(field_type).kind == TypeKind::Slice)
                throw DiagnosticError(DiagnosticKind::Semantic, "Slice enum payload awaits aggregate lifetime contracts", field.span);
            if (model_.types.is_storage(field_type) || field_type == model_.types.void_type() || model_.types.get(field_type).kind == TypeKind::Pointer)
                throw DiagnosticError(DiagnosticKind::Semantic, "enum payload requires a value type or immutable str; Buffer aggregates await memory contracts", field.span);
            fields.push_back(field_type);
            info.fields.push_back({field.name, field_type, field.span});
        }
        sizes.push_back(static_cast<std::uint32_t>(info.fields.size()));
        variants.push_back(std::move(info));
    }
    model_.types.set_variants(type, std::move(fields), std::move(sizes));
    model_.enums[id.value].variants = std::move(variants);
    model_.enums[id.value].standard_result = standard_result;
    state[type] = 2;
    self_type_ = saved_self;
}

std::optional<EnumConstructInfo> Semantic::enum_constructor(AstExprId id) {
    const auto& kind = ast_.expr(id).kind;
    const auto* call = std::get_if<AstCallExpr>(&kind);
    const auto* member = std::get_if<AstMemberExpr>(call ? &ast_.expr(call->callee).kind : &kind);
    if (!member) return {};
    const auto* owner = std::get_if<AstNameExpr>(&ast_.expr(member->object).kind);
    if (!owner || locals_.contains(owner->name) || !enum_names_.contains(owner->name)) return {};
    const auto& info = model_.enums.at(enum_names_.at(owner->name).value);
    for (std::size_t i = 0; i < info.variants.size(); ++i)
        if (info.variants[i].name == member->name) return EnumConstructInfo{info.type, static_cast<std::uint32_t>(i)};
    throw DiagnosticError(DiagnosticKind::Semantic, "unknown enum variant: " + member->name, ast_.expr(id).span);
}

TypeId Semantic::construct_enum(AstExprId id, const EnumConstructInfo& constructor) {
    const auto& expr = ast_.expr(id);
    const auto& fields = model_.enums.at(enum_types_.at(constructor.type).value).variants.at(constructor.variant).fields;
    const auto* call = std::get_if<AstCallExpr>(&expr.kind);
    if ((!call && !fields.empty()) || (call && call->arguments.size() != fields.size()))
        throw DiagnosticError(DiagnosticKind::Semantic, "incorrect enum payload argument count", expr.span);
    if (call) {
        for (const auto& name : call->argument_names)
            if (!name.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "enum constructors currently use positional arguments", expr.span);
        std::vector<TypeId> parameters;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            expression(call->arguments[i], fields[i].type);
            parameters.push_back(fields[i].type);
        }
        model_.expressions.emplace(call->callee, ExpressionInfo{model_.types.function_type(parameters, constructor.type), {}, {}});
    }
    model_.enum_constructors.emplace(id, constructor);
    model_.expressions.emplace(id, ExpressionInfo{constructor.type, {}, {}});
    return constructor.type;
}

void Semantic::refine_condition(AstExprId id, bool truth) {
    const auto& kind = ast_.expr(id).kind;
    if (const auto* test = std::get_if<AstIsNoneExpr>(&kind)) {
        const auto* name = std::get_if<AstNameExpr>(&ast_.expr(test->operand).kind);
        if (!name || !locals_.contains(name->name)) return;
        const auto local = locals_.at(name->name);
        if (model_.types.get(local.type).kind != TypeKind::Optional) return;
        narrowed_[local.id] = truth != test->negated ? model_.types.none() : model_.types.get(local.type).parameters.front();
    } else if (const auto* test = std::get_if<AstNotExpr>(&kind)) refine_condition(test->operand, !truth);
    else if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) {
        if ((binary->op == BinaryOp::And && truth) || (binary->op == BinaryOp::Or && !truth)) {
            refine_condition(binary->lhs, truth);
            refine_condition(binary->rhs, truth);
        }
    }
}

unsigned Semantic::match_statement(AstStmtId id, const AstMatchStmt& source, TypeId return_type) {
    auto context = known_type(source.value).value_or(literal_context(source.value));
    const auto type = expression(source.value, context);
    const auto kind = model_.types.get(type).kind;
    if (!model_.types.is_sum(type) && kind != TypeKind::Bool && kind != TypeKind::NoneValue)
        throw DiagnosticError(DiagnosticKind::Semantic, "match currently requires enum, Optional, bool or None", ast_.expr(source.value).span);
    const std::size_t count = model_.types.is_sum(type) ? model_.types.get(type).variant_sizes.size() : kind == TypeKind::Bool ? 2 : 1;
    std::set<std::uint32_t> covered;
    bool catchall = false;
    const auto outer = locals_;
    const auto before = narrowed_;
    unsigned flow = 0;
    std::vector<MatchArmInfo> arms;
    for (const auto& arm : source.arms) {
        locals_ = outer;
        narrowed_ = before;
        const auto& pattern = arm.pattern;
        if (catchall || covered.size() == count)
            throw DiagnosticError(DiagnosticKind::Semantic, "unreachable match case", pattern.span);
        MatchArmInfo info;
        std::vector<TypeId> fields;
        std::uint32_t offset = 0;
        if (pattern.kind == AstPattern::Kind::Variant) {
            const auto name = model_.types.name(type);
            if (kind != TypeKind::Enum || (pattern.owner != name && pattern.owner != name.substr(0, name.find('['))))
                throw DiagnosticError(DiagnosticKind::Semantic, "pattern must name a variant of the matched enum", pattern.span);
            const auto& variants = model_.enums.at(enum_types_.at(type).value).variants;
            for (std::size_t i = 0; i < variants.size(); ++i)
                if (variants[i].name == pattern.name) {
                    info.tag = static_cast<std::uint32_t>(i);
                    for (const auto& field : variants[i].fields) fields.push_back(field.type);
                }
            if (!info.tag) throw DiagnosticError(DiagnosticKind::Semantic, "unknown enum variant: " + pattern.name, pattern.span);
            offset = model_.types.variant_offset(type, *info.tag);
            if (pattern.fields.size() != fields.size())
                throw DiagnosticError(DiagnosticKind::Semantic, "incorrect pattern payload binding count", pattern.span);
        } else if (pattern.kind == AstPattern::Kind::None) {
            if (kind != TypeKind::Optional && kind != TypeKind::NoneValue)
                throw DiagnosticError(DiagnosticKind::Semantic, "None pattern requires Optional or None", pattern.span);
            info.tag = 0;
        } else if (pattern.kind == AstPattern::Kind::Boolean) {
            if (kind != TypeKind::Bool) throw DiagnosticError(DiagnosticKind::Semantic, "bool pattern requires bool", pattern.span);
            info.tag = pattern.boolean ? 1 : 0;
        } else catchall = true;
        if (info.tag && !covered.insert(*info.tag).second)
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate match case", pattern.span);
        if (kind == TypeKind::Optional && pattern.kind == AstPattern::Kind::None)
            if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(source.value).kind))
                narrowed_[outer.at(name->name).id] = model_.types.none();
        auto bind = [&](const std::string& name, TypeId binding_type, std::optional<std::uint32_t> field) {
            if (name == "_") return;
            if (locals_.contains(name)) throw DiagnosticError(DiagnosticKind::Semantic, "duplicate local: " + name, pattern.span);
            const SymbolId symbol{next_symbol_++};
            locals_.emplace(name, LocalSymbol{symbol, binding_type});
            info.bindings.push_back({name, {symbol, binding_type}, field, pattern.span});
        };
        for (std::size_t i = 0; i < fields.size(); ++i) bind(pattern.fields[i], fields[i], offset + static_cast<std::uint32_t>(i));
        if (pattern.kind == AstPattern::Kind::Binding) {
            const bool present = kind == TypeKind::Optional && covered.contains(0);
            bind(pattern.name, present ? model_.types.get(type).parameters.front() : type, present ? std::optional<std::uint32_t>{0} : std::nullopt);
            if (present) {
                if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(source.value).kind))
                    narrowed_[outer.at(name->name).id] = model_.types.get(type).parameters.front();
            }
        }
        flow |= statements(arm.body, return_type);
        arms.push_back(std::move(info));
    }
    if (!catchall && covered.size() != count)
        throw DiagnosticError(DiagnosticKind::Semantic, "non-exhaustive match: cover every variant or add case _", ast_.stmt(id).span);
    model_.matches.emplace(id, std::move(arms));
    locals_ = outer;
    // An arm may reassign the subject or another narrowed binding.
    narrowed_.clear();
    return flow;
}

}
