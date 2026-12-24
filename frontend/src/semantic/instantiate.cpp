#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/comptime.hpp"
#include "alloc.hpp"
#include "sync.hpp"
#include "collections.hpp"
#include "taipan/support/diagnostic.hpp"
#include <functional>

namespace taipan {
AstNamedType Semantic::type_argument(TypeId type, Span span) const {
    const auto& value = model_.types.get(type);
    if (value.kind == TypeKind::Pointer) {
        auto result = type_argument(value.parameters.front(), span);
        ++result.pointers;
        return result;
    }
    if (value.kind == TypeKind::Optional) return {"Optional", span, {type_argument(value.parameters.front(), span)}};
    if (model_.types.is_lock(type))
        return {value.kind == TypeKind::Mutex ? sync::mutex.symbol : sync::rwlock.symbol, span,
                {type_argument(value.parameters.front(), span)}};
    if (value.kind == TypeKind::Box) return {alloc::box.symbol, span, {type_argument(value.parameters.front(), span)}};
    if (model_.types.is_collection(type)) {
        AstNamedType result{value.kind == TypeKind::HashMap ? collections::map.symbol : collections::set.symbol, span};
        for (auto field : value.parameters) result.arguments.push_back(type_argument(field, span));
        return result;
    }
    if (value.kind == TypeKind::Storage) return {alloc::storage.symbol, span, {type_argument(value.parameters.front(), span)}};
    if (value.kind == TypeKind::Vec) return {"Vec", span, {type_argument(value.parameters.front(), span)}};
    if (value.kind == TypeKind::Slice) return {"Slice", span, {type_argument(value.parameters.front(), span)}};
    if (value.kind == TypeKind::Array) return {"Array", span, {type_argument(value.parameters.front(), span)}, 0, value.array_length};
    if (value.kind == TypeKind::NoneValue) return {"Optional", span, {{"None", span}}};
    if (value.kind == TypeKind::StringLiteral) return {"str", span};
    if (generics_) for (const auto& instance : generics_->instances())
        if (instance.name == value.nominal_name)
            return {instance.name.substr(0, instance.name.find('[')), span, instance.arguments};
    return {std::string(model_.types.name(type)), span};
}

void Semantic::check_lambda_capture(TypeId type, Span span) const {
    // Storage parameters are borrowed as managed handles. Their read-only
    // access is checked again using libmemprove's interprocedural effects.
    const auto& types = model_.types;
    std::set<TypeId> visited;
    const auto check = [&](auto&& self, TypeId id) -> void {
        if (!visited.insert(id).second || types.is_numeric(id) || id == types.boolean()
            || id == types.character() || id == types.string() || id == types.none() || types.is_storage(id)) return;
        const auto& value = types.get(id);
        if (value.resource || (value.kind != TypeKind::Struct && value.kind != TypeKind::Array && !types.is_sum(id)))
            throw DiagnosticError(DiagnosticKind::Semantic, "lambda cannot capture " + std::string(types.name(id)), span);
        for (const auto field : value.parameters) self(self, field);
    };
    check(check, type);
}

void Semantic::specialize_lambda(const AstCallExpr& call, const AstLambdaExpr& lambda, Span span) {
    if (call.arguments.size() != lambda.parameters.size())
        throw DiagnosticError(DiagnosticKind::Semantic, "incorrect lambda argument count", span);
    auto infer = [&](AstExprId id) {
        const auto type = known_type(id).value_or(literal_context(id));
        if (model_.types.is_scoped_handle(type))
            throw DiagnosticError(DiagnosticKind::Semantic, "lambda cannot accept or return a scoped handle", ast_.expr(id).span);
        return type == model_.types.string_literal() ? model_.types.string() : type;
    };
    // The source position identifies the expression across calls and modules.
    // '$' cannot occur in a source identifier.
    const auto origin = ast_.expr(call.callee).span;
    AstNamedType key{"$lambda" + std::to_string(origin.start), origin};
    AstFunction function;
    function.span = origin;
    std::unordered_map<std::string, LocalSymbol> parameters;
    for (std::size_t i = 0; i < call.arguments.size(); ++i) {
        const auto type = infer(call.arguments[i]);
        const auto& parameter = lambda.parameters[i];
        if (parameter.capture) check_lambda_capture(type, parameter.span);
        parameters.emplace(parameter.name, LocalSymbol{SymbolId{next_symbol_++}, type});
        key.arguments.push_back(type_argument(type, parameter.span));
        function.parameters.push_back({parameter.name, key.arguments.back(), parameter.span, parameter.capture});
    }
    function.name = GenericContext::spelling(key);
    if (functions_.contains(function.name)) {
        generics_->rewrite(call.callee, AstNameExpr{function.name});
        throw GenericRestart{};
    }
    // This pass always restarts after specialization. Infer in the lambda's
    // own scope. The next pass checks its body as an ordinary safe function.
    locals_ = std::move(parameters);
    narrowed_.clear();
    self_type_.reset();
    receiver_.reset();
    unsafe_depth_ = 0;
    function.return_type = type_argument(infer(lambda.body), ast_.expr(lambda.body).span);
    generics_->instantiate_lambda(call.callee, std::move(function), lambda.body);
}

void Semantic::specialize(AstExprId id, std::optional<TypeId> expected) {
    if (!generics_) return;
    const auto source = ast_.expr(id);
    auto resolve = [&](const AstNamedType& type) { return resolve_type(type); };
    auto normalize = [&](const AstNamedType& type) { return type_argument(resolve(type), type.span); };
    if (const auto* applied = std::get_if<AstTypeApplyExpr>(&source.kind)) {
        const auto* name = std::get_if<AstNameExpr>(&ast_.expr(applied->object).kind);
        if (name && !generics_->function(name->name)) {
            auto named = comptime_type(ast_, {name->name, source.span, applied->arguments});
            for (auto& argument : named.arguments)
                if (argument.value_type.empty()) argument = normalize(argument);
            const auto instance = generics_->type(named);
            if (!instance) throw DiagnosticError(DiagnosticKind::Semantic, "type arguments require a generic declaration", source.span);
            generics_->rewrite(id, AstNameExpr{*instance});
            throw GenericRestart{};
        }
        return;
    }
    const auto* call = std::get_if<AstCallExpr>(&source.kind);
    if (!call) {
        if (const auto* member = std::get_if<AstMemberExpr>(&source.kind)) {
            specialize(member->object);
            const auto* owner = std::get_if<AstNameExpr>(&ast_.expr(member->object).kind);
            if (owner && generics_->enumeration(owner->name)) {
                if (!expected) throw DiagnosticError(DiagnosticKind::Semantic, "cannot infer generic enum arguments; supply explicit type arguments", source.span);
                const auto context = type_argument(*expected, source.span);
                if (context.name != owner->name) throw DiagnosticError(DiagnosticKind::Semantic, "generic enum context mismatch", source.span);
                const auto instance = generics_->type(context).value();
                generics_->rewrite(member->object, AstNameExpr{instance});
                throw GenericRestart{};
            }
        }
        return;
    }
    auto callee_id = call->callee;
    const auto callee = ast_.expr(callee_id);
    if (const auto* lambda = std::get_if<AstLambdaExpr>(&callee.kind))
        specialize_lambda(*call, *lambda, source.span);
    const auto* applied = std::get_if<AstTypeApplyExpr>(&callee.kind);
    const auto* name = std::get_if<AstNameExpr>(applied ? &ast_.expr(applied->object).kind : &callee.kind);
    const AstFunction* function = name && !locals_.contains(name->name) ? generics_->function(name->name) : nullptr;
    const AstStruct* structure = name && !locals_.contains(name->name) ? generics_->structure(name->name) : nullptr;
    if (applied && layout_query(callee_id)) return;
    if (applied && name && !locals_.contains(name->name)
        && (name->name == "Vec" || name->name == alloc::storage.symbol || name->name == alloc::box.symbol
            || collections::is_collection(name->name) || sync::is_lock(name->name) || name->name == alloc::allocate.symbol || name->name == "core.ptr::null")) return;
    if (!function && applied) { specialize(callee_id); return; }
    const AstEnum* enumeration = nullptr;
    std::vector<AstField> fields;
    std::string declaration_name;
    const std::vector<AstGenericParameter>* parameters = nullptr;
    if (function) { parameters = &function->generics; declaration_name = function->name; }
    else if (structure) { parameters = &structure->generics; fields = structure->fields; declaration_name = structure->name; }
    else if (const auto* member = std::get_if<AstMemberExpr>(&callee.kind)) {
        specialize(member->object);
        const auto* owner = std::get_if<AstNameExpr>(&ast_.expr(member->object).kind);
        enumeration = owner && !locals_.contains(owner->name) ? generics_->enumeration(owner->name) : nullptr;
        if (!enumeration) return;
        declaration_name = enumeration->name; parameters = &enumeration->generics;
        bool found = false;
        for (const auto& variant : enumeration->variants) if (variant.name == member->name) { fields = variant.fields; found = true; }
        if (!found) throw DiagnosticError(DiagnosticKind::Semantic, "unknown generic enum variant", callee.span);
    } else return;
    ComptimeBindings bindings;
    auto parameter = [&](std::string_view name) -> const AstGenericParameter* {
        for (const auto& p : *parameters) if (p.name == name) return &p;
        return nullptr;
    };
    auto bind_value = [&](const AstGenericParameter& p, AstNamedType value) {
        if (!p.comptime || value.value_type != p.bound->name)
            throw DiagnosticError(DiagnosticKind::Semantic, "comptime argument type mismatch for " + p.name, source.span);
        const auto [it, inserted] = bindings.emplace(p.name, value);
        if (!inserted && it->second.name != value.name)
            throw DiagnosticError(DiagnosticKind::Semantic, "conflicting inference for comptime parameter " + p.name, source.span);
    };
    // Only direct occurrences bind a value. Check expressions such as N + 1
    // once all parameters have been inferred, independent of argument order.
    std::vector<std::pair<AstNamedType, AstNamedType>> deferred;
    auto extent = [&](const AstNamedType& formal, std::uint64_t length, Span span) {
        if (!infer_extent(ast_, *parameters, formal, length, span, bindings)) {
            AstNamedType actual{"Array", span};
            actual.array_length = length;
            deferred.emplace_back(formal, std::move(actual));
        }
    };
    std::function<void(const AstNamedType&, AstNamedType)> unify = [&](const AstNamedType& formal, AstNamedType actual) {
        const auto* p = parameter(formal.name);
        if (!actual.value_type.empty()) {
            if (p) bind_value(*p, std::move(actual));
            else deferred.emplace_back(formal, std::move(actual));
            return;
        }
        if (p) {
            if (p->comptime) throw DiagnosticError(DiagnosticKind::Semantic, "comptime value used as a type: " + p->name, formal.span);
            if (formal.pointers > actual.pointers) throw DiagnosticError(DiagnosticKind::Semantic, "generic pointer type mismatch", source.span);
            actual.pointers -= formal.pointers;
            if (const auto found = bindings.find(formal.name); found != bindings.end()) {
                if ((applied || expected) && found->second.name == "Optional" && found->second.arguments.size() == 1
                    && GenericContext::spelling(found->second.arguments.front()) == GenericContext::spelling(actual)) return;
                if (GenericContext::spelling(found->second) != GenericContext::spelling(actual))
                    throw DiagnosticError(DiagnosticKind::Semantic, "conflicting inference for type parameter " + formal.name, source.span);
            } else bindings.emplace(formal.name, std::move(actual));
            return;
        }
        if (formal.name != actual.name || formal.pointers != actual.pointers || formal.arguments.size() != actual.arguments.size())
            throw DiagnosticError(DiagnosticKind::Semantic, "generic argument type mismatch", source.span);
        if (actual.array_length) extent(formal, *actual.array_length, actual.span);
        for (std::size_t i = 0; i < formal.arguments.size(); ++i) unify(formal.arguments[i], actual.arguments[i]);
    };
    if (applied) {
        if (applied->arguments.size() != parameters->size()) throw DiagnosticError(DiagnosticKind::Semantic, "incorrect type argument count", callee.span);
        for (std::size_t i = 0; i < parameters->size(); ++i) {
            const auto& p = parameters->at(i);
            const auto& arg = applied->arguments[i];
            if (p.comptime) bind_value(p, comptime_argument(ast_, arg, *p.bound));
            else {
                if (!arg.value_type.empty() || (arg.name.empty() && arg.value_expr))
                    throw DiagnosticError(DiagnosticKind::Semantic, "expected a type argument for " + p.name, arg.span);
                bindings.emplace(p.name, normalize(arg));
            }
        }
    }
    const auto count = function ? function->parameters.size() : fields.size();
    if (call->arguments.size() != count) throw DiagnosticError(DiagnosticKind::Semantic, "incorrect generic argument count", source.span);
    auto formal_at = [&](std::size_t index) -> AstNamedType {
        if (function) return function->parameters[index].type;
        if (!call->argument_names.empty() && !call->argument_names[index].empty()) {
            for (const auto& field : fields) if (field.name == call->argument_names[index]) return field.type;
            throw DiagnosticError(DiagnosticKind::Semantic, "unknown generic constructor field", source.span);
        }
        return fields[index].type;
    };
    // Unadorned numeric/empty array literals take their element type from
    // explicit type arguments or the result context before defaulting to i64/f64.
    std::function<bool(AstExprId)> contextual_array = [&](AstExprId value) {
        if (ast_.expr(value).constant_type) return false;
        const auto* array = std::get_if<AstArrayExpr>(&ast_.expr(value).kind);
        if (!array) return false;
        for (const auto element : array->elements)
            if (!contextual_array(element) && known_type(element)) return false;
        return true;
    };
    for (std::size_t i = 0; i < count; ++i)
        if (const auto known = contextual_array(call->arguments[i]) ? std::nullopt : known_type(call->arguments[i])) {
            const auto formal = formal_at(i);
            if (*known == model_.types.none() && (formal.name == "Optional" || expected || bindings.contains(formal.name))) continue;
            unify(formal, type_argument(*known, ast_.expr(call->arguments[i]).span));
        }
    if (expected) {
        auto context = type_argument(*expected, source.span);
        const auto result = function ? function->return_type : AstNamedType{declaration_name, source.span, [&] {
            std::vector<AstNamedType> result;
            for (const auto& parameter : *parameters) result.push_back({parameter.name, parameter.span});
            return result;
        }()};
        bool none_argument = false;
        for (const auto argument : call->arguments)
            if (!contextual_array(argument)) none_argument |= known_type(argument) == model_.types.none();
        if (function && parameter(result.name) && context.name == "Optional" && !none_argument &&
            (!bindings.contains(result.name) || bindings.at(result.name).name != "Optional")) context = context.arguments.front();
        unify(result, context);
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!contextual_array(call->arguments[i]) && known_type(call->arguments[i])) continue;
        const auto formal = formal_at(i);
        if (contextual_array(call->arguments[i])) {
            // Length inference does not require an element type. In particular,
            // [] can bind N = 0 for Array[i32, N] without guessing an element.
            auto infer_extents = [&](auto&& self, const AstNamedType& type, AstExprId expr) -> void {
                const auto* array = std::get_if<AstArrayExpr>(&ast_.expr(expr).kind);
                if (!array || type.name != "Array" || type.arguments.size() != 1) return;
                extent(type, array->elements.size(), ast_.expr(expr).span);
                if (!array->elements.empty()) self(self, type.arguments.front(), array->elements.front());
            };
            std::function<bool(const AstNamedType&)> unbound = [&](const AstNamedType& type) {
                if (parameter(type.name) && !bindings.contains(type.name)) return true;
                for (const auto& argument : type.arguments) if (unbound(argument)) return true;
                return false;
            };
            if (unbound(formal)) {
                const auto& literal = std::get<AstArrayExpr>(ast_.expr(call->arguments[i]).kind);
                unify(formal, type_argument(array_literal_type(literal, ast_.expr(call->arguments[i]).span), ast_.expr(call->arguments[i]).span));
            } else infer_extents(infer_extents, formal, call->arguments[i]);
            continue;
        }
        if (parameter(formal.name) && !bindings.contains(formal.name))
            unify(formal, type_argument(literal_context(call->arguments[i]), ast_.expr(call->arguments[i]).span));
    }
    std::vector<AstNamedType> arguments;
    for (const auto& parameter : *parameters) {
        if (!bindings.contains(parameter.name)) {
            if (parameter.comptime) throw DiagnosticError(DiagnosticKind::Semantic,
                "cannot infer comptime parameter " + parameter.name + "; supply explicit generic arguments", source.span);
            throw DiagnosticError(DiagnosticKind::Semantic, "cannot infer type parameter " + parameter.name + "; supply explicit type arguments", source.span);
        }
        arguments.push_back(bindings.at(parameter.name));
    }
    for (const auto& [formal, actual] : deferred) {
        if (actual.array_length) {
            if (comptime_type(ast_, generics_->substitute(formal, bindings), bindings).array_length != actual.array_length)
                throw DiagnosticError(DiagnosticKind::Semantic, "generic array length mismatch", actual.span);
        } else if (comptime_argument(ast_, formal, {actual.value_type, actual.span}, bindings).name != actual.name) {
            throw DiagnosticError(DiagnosticKind::Semantic, "generic value argument mismatch", actual.span);
        }
    }
    std::string instance;
    if (function) instance = generics_->instantiate(*function, arguments);
    else instance = generics_->type({declaration_name, source.span, arguments}).value();
    if (enumeration) {
        const auto& member = std::get<AstMemberExpr>(callee.kind);
        generics_->rewrite(member.object, AstNameExpr{instance});
    } else generics_->rewrite(callee_id, AstNameExpr{instance});
    throw GenericRestart{};
}

void Semantic::generic_bounds() {
    if (!generics_) return;
    auto instances = generics_->instances();
    for (const auto& [key, call] : ast_.comptime_calls) {
        const auto* target = generics_->function(call.name);
        if (!target) throw DiagnosticError(DiagnosticKind::Semantic, "unknown comptime generic: " + call.name, call.span);
        instances.push_back({key, target->generics, call.arguments, call.span});
    }
    for (const auto& instance : instances) {
        std::map<std::string, AstNamedType> bindings;
        for (std::size_t i = 0; i < instance.parameters.size(); ++i) bindings.emplace(instance.parameters[i].name, instance.arguments[i]);
        for (std::size_t i = 0; i < instance.parameters.size(); ++i) {
            const auto& parameter = instance.parameters[i];
            if (parameter.comptime || !parameter.bound) continue;
            const auto argument = resolve_type(instance.arguments[i]);
            const auto bound = comptime_type(ast_, generics_->substitute(*parameter.bound, bindings), bindings);
            const auto normalized = generics_->type(bound).value_or(bound.name);
            const auto found = proto_names_.find(normalized);
            if (found == proto_names_.end()) throw DiagnosticError(DiagnosticKind::Semantic, "generic bound must be a proto", parameter.span);
            const auto protocol = model_.protocols.at(found->second.value).self_type;
            bool conforms = false;
            if (model_.types.get(argument).kind == TypeKind::Vec && generics_->standard_protocol(bound.name)) {
                const auto element = model_.types.get(argument).parameters.front();
                conforms = bound.name == "Sized" || (bound.arguments.size() == 1 && resolve_type(bound.arguments.front()) == element);
            }
            for (const auto& item : model_.conformances)
                conforms |= item.type == argument && model_.protocols.at(item.proto.value).self_type == protocol;
            if (!conforms) throw DiagnosticError(DiagnosticKind::Semantic, "type argument does not follow required proto: " + std::string(model_.types.name(protocol)), instance.span);
        }
    }
}
}
