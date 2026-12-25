#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/comptime.hpp"
#include "taipan/semantic/types.hpp"
#include "taipan/semantic/symbols.hpp"
#include "taipan/support/diagnostic.hpp"
#include "alloc.hpp"
#include "sync.hpp"
#include "result.hpp"
#include "taipan/semantic/prelude.hpp"
#include <set>

namespace taipan {
namespace {
[[noreturn]] void fail(std::string message, Span span) { throw DiagnosticError(DiagnosticKind::Semantic, std::move(message), span); }
}

bool infer_extent(const Ast& ast, const std::vector<AstGenericParameter>& parameters,
                  const AstNamedType& formal, std::uint64_t length, Span span, ComptimeBindings& bindings) {
    if (!formal.value_expr) {
        if (formal.array_length != length) fail("generic array length mismatch", span);
        return true;
    }
    const auto* name = std::get_if<AstNameExpr>(&ast.expr(*formal.value_expr).kind);
    if (!name) return false;
    for (const auto& p : parameters) if (p.comptime && p.name == name->name) {
        static const TypeStore types;
        const auto type = types.named_integer(p.bound->name);
        if (!type) fail("array length requires an integer parameter", p.span);
        const auto bits = types.integer_width(*type) - types.integer_signed(*type);
        if (bits < 64 && length >= (std::uint64_t{1} << bits)) fail("array length exceeds comptime parameter range", span);
        AstNamedType value{std::to_string(length), span};
        value.value_type = p.bound->name;
        const auto [it, inserted] = bindings.emplace(p.name, value);
        if (!inserted && (it->second.name != value.name || it->second.value_type != value.value_type))
            fail("conflicting inference for comptime parameter " + p.name, span);
        return true;
    }
    return false;
}

std::string GenericContext::spelling(const AstNamedType& type) {
    std::string result = type.name;
    if (!type.arguments.empty()) {
        result += '[';
        for (std::size_t i = 0; i < type.arguments.size(); ++i) {
            if (i) result += ',';
            result += spelling(type.arguments[i]);
        }
        if (type.array_length) result += ',' + std::to_string(*type.array_length);
        result += ']';
    }
    result.append(type.pointers, '*');
    return result;
}

AstNamedType GenericContext::substitute(AstNamedType type, const std::map<std::string, AstNamedType>& bindings) {
    if (const auto found = bindings.find(type.name); found != bindings.end()) {
        if (!type.arguments.empty()) fail("type parameter cannot take type arguments", type.span);
        auto result = found->second;
        result.pointers += type.pointers;
        result.span = type.span;
        return result;
    }
    for (auto& argument : type.arguments) argument = substitute(std::move(argument), bindings);
    return type;
}

std::map<std::string, AstNamedType> GenericContext::bind(const std::vector<AstGenericParameter>& parameters,
                                                       const std::vector<AstNamedType>& arguments, Span span) const {
    if (parameters.size() != arguments.size()) fail("incorrect type argument count", span);
    std::map<std::string, AstNamedType> result;
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        if (arguments[i].name == "auto") fail("auto is not a concrete type argument", span);
        if (parameters[i].comptime) {
            if (arguments[i].value_type != parameters[i].bound->name || arguments[i].pointers)
                fail("expected a comptime " + parameters[i].bound->name + " argument for " + parameters[i].name, arguments[i].span);
        } else if (!arguments[i].value_type.empty() || arguments[i].value_expr) {
            fail("expected a type argument for " + parameters[i].name, arguments[i].span);
        }
        result.emplace(parameters[i].name, arguments[i]);
    }
    return result;
}

GenericContext::GenericContext(Ast& ast) : ast_(ast), source_storage_(std::make_shared<Ast>(ast)), source_(*source_storage_) {
    std::vector<AstFunction> functions;
    std::vector<AstStruct> structures;
    std::vector<AstEnum> enums;
    std::vector<AstProto> protocols;
    std::map<AstStructId, AstStructId> owners;
    std::map<AstFunctionId, AstFunctionId> methods;
    auto reserve = [&](const auto& declaration, unsigned kind) {
        if (kind != 4 && (declaration.name == "Array" || declaration.name == "Slice" || declaration.name == "Vec")) fail("reserved type name: " + declaration.name, declaration.span);
        if (kind != 4 && find_builtin(declaration.name) == BuiltinId::IntegerConvert) fail("reserved type name: " + declaration.name, declaration.span);
        if (kind != 4 && (declaration.name == "i32" || declaration.name == "i64" || declaration.name == "u32" || declaration.name == "bool"
            || declaration.name == "f32" || declaration.name == "f64" || declaration.name == "char" || declaration.name == "str" || declaration.name == "Buffer"
            || declaration.name == "Self" || declaration.name == "Optional" || declaration.name == "None")) fail("reserved type name: " + declaration.name, declaration.span);
        if (!kinds_.emplace(declaration.name, kind).second) fail("duplicate type declaration: " + declaration.name, declaration.span);
        std::set<std::string> names;
        for (const auto& parameter : declaration.generics) {
            if (parameter.name == "Array" || parameter.name == "Slice" || parameter.name == "Vec") fail("reserved type parameter name: " + parameter.name, parameter.span);
            if (find_builtin(parameter.name) == BuiltinId::IntegerConvert) fail("reserved type parameter name: " + parameter.name, parameter.span);
            if (parameter.name == "i32" || parameter.name == "i64" || parameter.name == "u32" || parameter.name == "bool"
                || parameter.name == "f32" || parameter.name == "f64" || parameter.name == "char" || parameter.name == "str" || parameter.name == "Buffer"
                || parameter.name == "Self" || parameter.name == "Optional") fail("reserved type parameter name: " + parameter.name, parameter.span);
            if (!names.insert(parameter.name).second) fail("duplicate type parameter: " + parameter.name, parameter.span);
        }
    };
    for (std::size_t i = 0; i < source_.structures().size(); ++i) {
        const auto& declaration = source_.structures()[i];
        reserve(declaration, 1);
        if (!declaration.generics.empty()) continue;
        owners.emplace(AstStructId{static_cast<std::uint32_t>(i)}, AstStructId{static_cast<std::uint32_t>(structures.size())});
        structures.push_back(declaration);
    }
    for (const auto& declaration : source_.enums()) { reserve(declaration, 2); if (declaration.generics.empty()) enums.push_back(declaration); }
    for (const auto& declaration : source_.protocols()) { reserve(declaration, 3); if (declaration.generics.empty()) protocols.push_back(declaration); }
    for (std::size_t i = 0; i < source_.functions().size(); ++i) {
        auto declaration = source_.functions()[i];
        if (declaration.foreign && !declaration.generics.empty()) fail("external declarations cannot have type parameters", declaration.span);
        if (!declaration.generics.empty()) {
            if (declaration.owner) fail("method-specific type parameters are not yet supported", declaration.span);
            for (const auto& attribute : declaration.attributes) {
                if (attribute.name == "requires" || attribute.name == "ensures")
                    fail("contracts require a concrete function", attribute.span);
                if (attribute.name == "test" || attribute.name == "property")
                    fail("generic test requires a concrete wrapper test", attribute.span);
            }
            reserve(declaration, 4);
            continue;
        }
        if (declaration.owner) {
            if (!owners.contains(*declaration.owner)) continue;
            declaration.owner = owners.at(*declaration.owner);
        }
        methods.emplace(AstFunctionId{static_cast<std::uint32_t>(i)}, AstFunctionId{static_cast<std::uint32_t>(functions.size())});
        functions.push_back(std::move(declaration));
    }
    for (auto& structure : structures) for (auto& method : structure.methods) method = methods.at(method);
    for (const auto& protocol : prelude::protocols()) {
        if (kinds_.contains(protocol.name)) continue;
        reserve(protocol, 3);
        standard_protocols_.insert(protocol.name);
        source_storage_->add_proto(protocol);
        if (protocol.generics.empty()) {
            // Do not add unused prelude declarations to a consumer's AST.
            const auto mentions = [&](const auto& declaration) {
                for (const auto& p : declaration.generics)
                    if (p.bound && p.bound->name == protocol.name) return true;
                return false;
            };
            bool used = false;
            for (const auto& d : source_.functions()) used |= mentions(d);
            for (const auto& d : source_.structures()) used |= mentions(d);
            for (const auto& d : source_.enums()) used |= mentions(d);
            for (const auto& d : source_.protocols()) used |= mentions(d);
            for (const auto& expr : source_.expressions())
                if (const auto* name = std::get_if<AstNameExpr>(&expr.kind)) used |= name->name == protocol.name;
            if (used) protocols.push_back(protocol);
        }
    }
    // An existing user type named Result retains its own nominal identity.
    if (!kinds_.contains("Result")) {
        auto result = standard_result();
        reserve(result, 2);
        source_storage_->add_enum(std::move(result));
        standard_result_ = true;
    }
    ast_.set_declarations(std::move(functions), std::move(structures), std::move(enums), std::move(protocols));
    ast_.preserve_generic_source(source_storage_);
    std::set<std::string> function_names;
    for (const auto& function : source_.functions()) if (!function.owner)
        if (!function_names.insert(function.name).second) fail("duplicate function: " + function.name, function.span);
    validate_contracts();
}

const AstFunction* GenericContext::function(std::string_view name) const {
    for (const auto& function : source_.functions()) if (!function.owner && function.name == name && !function.generics.empty()) return &function;
    return nullptr;
}
const AstStruct* GenericContext::structure(std::string_view name) const {
    for (const auto& structure : source_.structures()) if (structure.name == name && !structure.generics.empty()) return &structure;
    return nullptr;
}
const AstEnum* GenericContext::enumeration(std::string_view name) const {
    for (const auto& enumeration : source_.enums()) if (enumeration.name == name && !enumeration.generics.empty()) return &enumeration;
    return nullptr;
}

AstExprId GenericContext::expression(AstExprId id, const std::map<std::string, AstNamedType>& bindings) {
    auto result = source_.expr(id);
    auto child = [&](AstExprId& id) { id = expression(id, bindings); };
    std::visit([&](auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (requires { value.operand; }) child(value.operand);
        else if constexpr (std::is_same_v<T, AstNameExpr>) {
            // Value parameters are materialized with their declared scalar
            // type by prepare_comptime, never as synthetic identifiers.
            if (const auto found = bindings.find(value.name); found != bindings.end() && found->second.value_type.empty())
                value.name = spelling(found->second);
        } else if constexpr (std::is_same_v<T, AstBinaryExpr>) { child(value.lhs); child(value.rhs); }
        else if constexpr (std::is_same_v<T, AstCallExpr>) { child(value.callee); for (auto& arg : value.arguments) child(arg); }
        else if constexpr (std::is_same_v<T, AstTypeApplyExpr>) {
            child(value.object);
            for (auto& argument : value.arguments) argument = substitute(argument, bindings);
        } else if constexpr (std::is_same_v<T, AstMemberExpr>) child(value.object);
        else if constexpr (std::is_same_v<T, AstIndexExpr>) { child(value.object); child(value.index); }
        else if constexpr (std::is_same_v<T, AstArrayExpr>) { for (auto& element : value.elements) child(element); }
        else if constexpr (std::is_same_v<T, AstSliceExpr>) {
            child(value.object);
            for (auto* item : {&value.start, &value.stop, &value.step}) if (*item) child(**item);
        }
    }, result.kind);
    return ast_.add_expr(std::move(result));
}

std::vector<AstStmtId> GenericContext::body(const std::vector<AstStmtId>& source, const std::map<std::string, AstNamedType>& bindings) {
    std::vector<AstStmtId> result;
    for (const auto id : source) {
        auto stmt = source_.stmt(id);
        auto expr = [&](AstExprId& id) { id = expression(id, bindings); };
        auto block = [&](std::vector<AstStmtId>& ids) { ids = body(ids, bindings); };
        std::visit([&](auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, AstVariableStmt>) { value.type = substitute(value.type, bindings); expr(value.initializer); }
            else if constexpr (std::is_same_v<T, AstReturnStmt>) { if (value.value) expr(*value.value); }
            else if constexpr (std::is_same_v<T, AstFieldAssignStmt>) { expr(value.target); expr(value.value); }
            else if constexpr (std::is_same_v<T, AstAssignStmt> || std::is_same_v<T, AstExprStmt>) expr(value.value);
            else if constexpr (std::is_same_v<T, AstPointerAssignStmt>) { expr(value.pointer); expr(value.value); }
            else if constexpr (std::is_same_v<T, AstIfStmt>) { expr(value.condition); block(value.yes); block(value.no); }
            else if constexpr (std::is_same_v<T, AstWhileStmt>) { expr(value.condition); block(value.body); block(value.otherwise); }
            else if constexpr (std::is_same_v<T, AstForStmt>) { expr(value.iterable); block(value.body); block(value.otherwise); }
            else if constexpr (std::is_same_v<T, AstUnsafeStmt> || std::is_same_v<T, AstComptimeStmt>) block(value.body);
            else if constexpr (std::is_same_v<T, AstWithStmt>) { expr(value.context); block(value.body); }
            else if constexpr (std::is_same_v<T, AstMatchStmt>) {
                expr(value.value);
                for (auto& arm : value.arms) {
                    if (bindings.contains(arm.pattern.owner)) arm.pattern.owner = spelling(bindings.at(arm.pattern.owner));
                    block(arm.body);
                }
            }
        }, stmt.kind);
        result.push_back(ast_.add_stmt(std::move(stmt)));
    }
    return result;
}

AstFunction GenericContext::clone(AstFunction function, const std::map<std::string, AstNamedType>& bindings) {
    for (auto& parameter : function.parameters) parameter.type = substitute(parameter.type, bindings);
    function.return_type = substitute(function.return_type, bindings);
    function.body = body(function.body, bindings);
    for (auto& attribute : function.attributes) for (auto& argument : attribute.arguments) argument = expression(argument, bindings);
    function.generics.clear();
    prepare_comptime(ast_, function, bindings);
    return function;
}

std::optional<std::string> GenericContext::type(const AstNamedType& input) {
    if (!kinds_.contains(input.name) || kinds_.at(input.name) == 4) return {};
    const std::vector<AstGenericParameter>* parameters = nullptr;
    for (const auto& value : source_.structures()) if (value.name == input.name) parameters = &value.generics;
    for (const auto& value : source_.enums()) if (value.name == input.name) parameters = &value.generics;
    for (const auto& value : source_.protocols()) if (value.name == input.name) parameters = &value.generics;
    if (!parameters || parameters->empty()) return {};
    const auto named = comptime_type(ast_, input);
    const auto bindings = bind(*parameters, named.arguments, named.span);
    const auto key = spelling(named);
    if (cache_.contains(key)) return cache_.at(key);
    if (instances_.size() >= 256) fail("generic instantiation limit exceeded (possible expanding recursion)", named.span);
    cache_.emplace(key, key);
    instances_.push_back({key, *parameters, named.arguments, named.span});
    auto resolve_field = [&](AstField& field) {
        field.type = comptime_type(ast_, substitute(field.type, bindings), bindings);
    };
    if (const auto* source = structure(named.name)) {
        auto structure = *source;
        structure.name = key; structure.generics.clear(); structure.methods.clear();
        for (auto& field : structure.fields) resolve_field(field);
        for (auto& attribute : structure.attributes) for (auto& argument : attribute.arguments) {
            argument = expression(argument, bindings);
            if (auto* applied = std::get_if<AstTypeApplyExpr>(&ast_.edit_expr(argument).kind)) {
                if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(applied->object).kind))
                    applied->arguments = comptime_type(ast_, {name->name, attribute.span, applied->arguments}, bindings).arguments;
            }
        }
        const AstStructId owner{static_cast<std::uint32_t>(ast_.structures().size())};
        for (const auto id : source->methods) {
            auto function = clone(source_.function(id), bindings);
            function.owner = owner;
            structure.methods.push_back(ast_.add_function(std::move(function)));
        }
        ast_.add_struct(std::move(structure));
    } else if (const auto* source = enumeration(named.name)) {
        auto enumeration = *source;
        enumeration.name = key; enumeration.generics.clear();
        for (auto& variant : enumeration.variants) for (auto& field : variant.fields) resolve_field(field);
        const bool result = standard_result_ && named.name == "Result";
        if (result) {
            enumeration.span = named.span;
            for (auto& variant : enumeration.variants) {
                auto& field = variant.fields.front();
                field.span = field.type.span = named.span;
            }
        }
        const auto id = ast_.add_enum(std::move(enumeration));
        if (result) results_.insert(id);
    } else {
        for (const auto& source : source_.protocols()) if (source.name == named.name) {
            auto proto = source;
            proto.name = key; proto.generics.clear();
            for (auto& requirement : proto.requirements) requirement = clone(requirement, bindings);
            ast_.add_proto(std::move(proto));
        }
    }
    throw GenericRestart{};
}

std::string GenericContext::instantiate(const AstFunction& source, const std::vector<AstNamedType>& arguments) {
    const auto bindings = bind(source.generics, arguments, source.span);
    const auto key = spelling(AstNamedType{source.name, source.span, arguments});
    if (cache_.contains(key)) return cache_.at(key);
    if (instances_.size() >= 256) fail("generic instantiation limit exceeded (possible expanding recursion)", source.span);
    cache_.emplace(key, key);
    instances_.push_back({key, source.generics, arguments, source.span});
    auto function = clone(source, bindings);
    function.name = key;
    (void)ast_.add_function(std::move(function));
    throw GenericRestart{};
}

void GenericContext::instantiate_lambda(AstExprId callee, AstFunction function, AstExprId body) {
    const auto span = ast_.expr(body).span;
    if (function.return_type.name == "None" && !function.return_type.pointers)
        function.body.push_back(ast_.add_stmt({AstExprStmt{body}, span}));
    else
        function.body.push_back(ast_.add_stmt({AstReturnStmt{body}, span}));
    rewrite(callee, AstNameExpr{function.name});
    (void)ast_.add_function(std::move(function));
    throw GenericRestart{};
}

void GenericContext::validate_contracts() {
    auto validate = [&](const auto& declaration) {
        for (const auto& parameter : declaration.generics) {
            if (parameter.comptime) {
                if (!parameter.bound || !comptime_scalar(*parameter.bound))
                    fail("comptime parameter requires an integer, bool or char type", parameter.span);
                continue;
            }
            if (!parameter.bound) continue;
            bool found = false;
            for (const auto& proto : source_.protocols()) if (proto.name == parameter.bound->name) {
                found = !parameter.bound->pointers && parameter.bound->arguments.size() == proto.generics.size();
            }
            if (!found) fail("generic bound must name a proto with matching type arguments", parameter.span);
        }
    };
    for (const auto& value : source_.functions()) validate(value);
    for (const auto& value : source_.structures()) validate(value);
    for (const auto& value : source_.enums()) validate(value);
    for (const auto& value : source_.protocols()) validate(value);
    // Check operations on abstract T even when the declaration is never instantiated.
    for (const auto& function : source_.functions()) {
        auto generic_parameters = function.generics;
        if (function.owner) generic_parameters = source_.structure(*function.owner).generics;
        if (generic_parameters.empty()) continue;
        std::map<std::string, const AstGenericParameter*> parameters;
        std::set<std::string> values;
        std::map<std::string, std::string> locals;
        for (const auto& parameter : generic_parameters) {
            if (parameter.comptime) {
                values.insert(parameter.name);
                locals.emplace(parameter.name, parameter.bound->name);
            } else parameters.emplace(parameter.name, &parameter);
        }
        auto check_shadow = [&](const std::string& name, std::string role, Span span) {
            if (values.contains(name)) fail(role + " shadows a comptime parameter", span);
            if (parameters.contains(name)) fail(role + " shadows a type parameter", span);
        };
        std::map<std::string, AstNamedType> symbolic_types;
        auto token = [&](AstNamedType type) {
            const auto name = spelling(type);
            symbolic_types.insert_or_assign(name, std::move(type));
            return name;
        };
        for (const auto& parameter : function.parameters) {
            check_shadow(parameter.name, "value parameter", parameter.span);
            auto type = parameter.type;
            if (function.owner && type.name == "Self") {
                const auto& owner = source_.structure(*function.owner);
                type.name = owner.name;
                for (const auto& generic : owner.generics) type.arguments.push_back({generic.name, generic.span});
            }
            locals.emplace(parameter.name, token(type));
        }
        auto sequence_bound = [&](const std::string& owner, const std::string& name) -> const AstNamedType* {
            if (!parameters.contains(owner) || !standard_protocol(name)) return nullptr;
            const auto& bound = parameters.at(owner)->bound;
            return bound && bound->name == name ? &*bound : nullptr;
        };
        std::function<std::string(AstExprId)> expression = [&](AstExprId id) -> std::string {
            const auto& value = source_.expr(id);
            if (const auto* name = std::get_if<AstNameExpr>(&value.kind)) {
                if (locals.contains(name->name)) return locals.at(name->name);
                for (const auto id : source_.comptime)
                    if (const auto* decl = std::get_if<AstVariableStmt>(&source_.stmt(id).kind); decl && decl->name == name->name)
                        return decl->type.name == "auto" ? std::string{} : decl->type.name;
                if (parameters.contains(name->name)) fail("type parameter is not a runtime value", value.span);
                if (kinds_.contains(name->name) || find_builtin(name->name)) return {};
                for (const auto& candidate : source_.functions()) if (!candidate.owner && candidate.name == name->name) return {};
                fail("unknown local or function in generic declaration: " + name->name, value.span);
            }
            if (const auto* member = std::get_if<AstMemberExpr>(&value.kind)) {
                const auto* type_name = std::get_if<AstNameExpr>(&source_.expr(member->object).kind);
                const auto owner = type_name && parameters.contains(type_name->name) ? type_name->name : expression(member->object);
                if (parameters.contains(owner)) {
                    const auto* parameter = parameters.at(owner);
                    if (!parameter->bound) fail("generic member access requires a proto bound on " + owner, value.span);
                    for (const auto& proto : source_.protocols()) if (proto.name == parameter->bound->name)
                        for (const auto& requirement : proto.requirements) if (requirement.name == member->name) {
                            // Retain the abstract target even when no concrete call instantiates this body.
                            if (!standard_protocol(proto.name)) method_uses_[value.span] = requirement.span;
                            std::map<std::string, AstNamedType> bindings{{"Self", {owner, value.span}}};
                            for (std::size_t i = 0; i < proto.generics.size(); ++i) bindings.emplace(proto.generics[i].name, parameter->bound->arguments[i]);
                            return token(substitute(requirement.return_type, bindings));
                        }
                    fail("member is not provided by the generic proto bound: " + member->name, value.span);
                }
                if (symbolic_types.contains(owner)) {
                    const auto owner_type = symbolic_types.at(owner);
                    if (owner_type.arguments.size() == 1 &&
                        ((owner_type.name == sync::mutex.symbol && member->name == "lock")
                         || (owner_type.name == sync::rwlock.symbol && (member->name == "read" || member->name == "write"))))
                        return token(owner_type.arguments.front());
                    for (const auto& structure : source_.structures()) if (structure.name == owner_type.name) {
                        std::map<std::string, AstNamedType> bindings{{"Self", owner_type}};
                        for (std::size_t i = 0; i < structure.generics.size() && i < owner_type.arguments.size(); ++i)
                            bindings.emplace(structure.generics[i].name, owner_type.arguments[i]);
                        for (const auto& field : structure.fields) if (field.name == member->name) return token(substitute(field.type, bindings));
                        for (const auto method : structure.methods)
                            if (source_.function(method).name == member->name) {
                                method_uses_[value.span] = source_.function(method).span;
                                return token(substitute(source_.function(method).return_type, bindings));
                            }
                    }
                }
                return {};
            }
            if (const auto* binary = std::get_if<AstBinaryExpr>(&value.kind)) {
                const auto lhs = expression(binary->lhs), rhs = expression(binary->rhs);
                if (parameters.contains(lhs) || parameters.contains(rhs)) fail("operator on a type parameter requires an explicit proto operation", value.span);
            } else if (const auto* call = std::get_if<AstCallExpr>(&value.kind)) {
                auto result = expression(call->callee);
                const auto& called = source_.expr(call->callee).kind;
                const auto* application = std::get_if<AstTypeApplyExpr>(&called);
                const auto* name = std::get_if<AstNameExpr>(application ? &source_.expr(application->object).kind : &called);
                if (application && name && sync::is_lock(name->name))
                    result = token({name->name, value.span, application->arguments});
                std::optional<std::vector<AstNamedType>> method_parameters;
                if (const auto* member = std::get_if<AstMemberExpr>(&called)) {
                    const auto* type_name = std::get_if<AstNameExpr>(&source_.expr(member->object).kind);
                    const bool type_access = type_name && parameters.contains(type_name->name);
                    const auto owner = type_access ? type_name->name : expression(member->object);
                    const AstFunction* method = nullptr;
                    std::map<std::string, AstNamedType> substitution;
                    if (parameters.contains(owner) && parameters.at(owner)->bound) {
                        const auto& bound = *parameters.at(owner)->bound;
                        substitution.emplace("Self", AstNamedType{owner, value.span});
                        for (const auto& proto : source_.protocols()) if (proto.name == bound.name) {
                            for (std::size_t i = 0; i < proto.generics.size(); ++i) substitution.emplace(proto.generics[i].name, bound.arguments[i]);
                            for (const auto& requirement : proto.requirements) if (requirement.name == member->name) method = &requirement;
                        }
                    } else if (symbolic_types.contains(owner)) {
                        const auto& type = symbolic_types.at(owner);
                        substitution.emplace("Self", type);
                        for (const auto& structure : source_.structures()) if (structure.name == type.name) {
                            for (std::size_t i = 0; i < structure.generics.size() && i < type.arguments.size(); ++i) substitution.emplace(structure.generics[i].name, type.arguments[i]);
                            for (const auto id : structure.methods) if (source_.function(id).name == member->name) method = &source_.function(id);
                        }
                    }
                    if (method) {
                        if (type_access && !method->parameters.empty() && method->parameters.front().name == "self") fail("generic method contract requires an instance receiver", value.span);
                        method_parameters.emplace();
                        for (std::size_t i = 0; i < method->parameters.size(); ++i)
                            if (i || method->parameters[i].name != "self") method_parameters->push_back(substitute(method->parameters[i].type, substitution));
                        if (method_parameters->size() != call->arguments.size()) fail("generic method argument count does not match its contract", value.span);
                    }
                }
                const AstFunction* target = nullptr;
                if (name) {
                    if (parameters.contains(name->name)) fail("constructing an abstract type requires a proto factory operation", value.span);
                    for (const auto& candidate : source_.functions()) if (!candidate.owner && candidate.name == name->name) target = &candidate;
                }
                std::map<std::string, AstNamedType> bindings;
                if (target && application) {
                    if (application->arguments.size() != target->generics.size()) fail("incorrect type argument count", value.span);
                    for (std::size_t i = 0; i < target->generics.size(); ++i) bindings.emplace(target->generics[i].name, application->arguments[i]);
                }
                std::size_t index = 0;
                for (const auto argument : call->arguments) {
                    const auto type = expression(argument);
                    if (method_parameters && index < method_parameters->size()) {
                        const auto formal = spelling(method_parameters->at(index));
                        if ((parameters.contains(type) || parameters.contains(formal)) && !type.empty() && type != formal)
                            fail("generic method argument is not guaranteed by its proto contract", source_.expr(argument).span);
                        const auto& argument_kind = source_.expr(argument).kind;
                        if (parameters.contains(formal) && (std::holds_alternative<AstIntegerExpr>(argument_kind) || std::holds_alternative<AstStringExpr>(argument_kind) || std::holds_alternative<AstCharExpr>(argument_kind)
                            || std::holds_alternative<AstBoolExpr>(argument_kind) || std::holds_alternative<AstFloatExpr>(argument_kind)))
                            fail("concrete method argument cannot satisfy an arbitrary type parameter", source_.expr(argument).span);
                    }
                    if (name && parameters.contains(type) && find_builtin(name->name)
                        && !(name->name == "len" && sequence_bound(type, "Sized"))) fail("builtin on a type parameter requires a concrete type or proto operation", value.span);
                    if (target && index < target->parameters.size() && symbolic_types.contains(type)) {
                        const auto& formal = target->parameters[index].type;
                        bool generic = false;
                        for (const auto& parameter : target->generics) generic |= parameter.name == formal.name;
                        if (generic && !formal.pointers) {
                            if (bindings.contains(formal.name) && spelling(bindings.at(formal.name)) != type)
                                fail("generic call has conflicting abstract type arguments", value.span);
                            bindings.insert_or_assign(formal.name, symbolic_types.at(type));
                        }
                        else if (parameters.contains(type) && spelling(formal) != type)
                            fail("abstract type cannot be passed to a concrete parameter", value.span);
                    }
                    ++index;
                }
                if (target) {
                    for (const auto& parameter : target->generics) if (!parameter.comptime && parameter.bound && bindings.contains(parameter.name)) {
                        const auto argument = bindings.at(parameter.name);
                        if (parameters.contains(argument.name)) {
                            const auto* actual = parameters.at(argument.name);
                            if (!actual->bound || spelling(*actual->bound) != spelling(substitute(*parameter.bound, bindings)))
                                fail("generic call requires a proto bound guaranteed by the caller", value.span);
                        }
                    }
                    result = token(substitute(target->return_type, bindings));
                }
                return result;
            } else if (const auto* propagation = std::get_if<AstPropagateExpr>(&value.kind)) {
                const auto input = expression(propagation->operand);
                if (parameters.contains(input)) fail("error propagation requires a Result[T, E] operand", value.span);
                if (standard_result_ && symbolic_types.contains(input)) {
                    const auto& result = symbolic_types.at(input);
                    if (result.name == "Result" && result.arguments.size() == 2) return token(result.arguments.front());
                }
            } else if (const auto* load = std::get_if<AstDereferenceExpr>(&value.kind)) {
                const auto pointer = expression(load->operand);
                if (symbolic_types.contains(pointer)) {
                    auto type = symbolic_types.at(pointer);
                    if (type.pointers) { --type.pointers; return token(type); }
                    if (type.name == alloc::box.symbol && type.arguments.size() == 1) return token(type.arguments.front());
                }
            } else if (const auto* index = std::get_if<AstIndexExpr>(&value.kind)) {
                const auto owner = expression(index->object);
                (void)expression(index->index);
                if (const auto* bound = sequence_bound(owner, "Indexable")) return token(bound->arguments.at(0));
                if (parameters.contains(owner)) fail("generic indexing requires a declared proto operation", value.span);
                if (symbolic_types.contains(owner) && (symbolic_types.at(owner).name == "Array" || symbolic_types.at(owner).name == "Slice" || symbolic_types.at(owner).name == "Vec" || symbolic_types.at(owner).name == alloc::storage.symbol)) return token(symbolic_types.at(owner).arguments.front());
            } else if (const auto* array = std::get_if<AstArrayExpr>(&value.kind)) {
                for (const auto element : array->elements) (void)expression(element);
            } else if (const auto* slice = std::get_if<AstSliceExpr>(&value.kind)) {
                const auto owner = expression(slice->object);
                for (const auto item : {slice->start, slice->stop, slice->step}) if (item) (void)expression(*item);
                if (parameters.contains(owner)) fail("generic slicing requires a declared proto operation", value.span);
                if (owner == "Buffer") return token({"Slice", value.span, {{"u8", value.span}}});
                if (symbolic_types.contains(owner) && (symbolic_types.at(owner).name == "Array" || symbolic_types.at(owner).name == "Slice" || symbolic_types.at(owner).name == "Vec" || symbolic_types.at(owner).name == alloc::storage.symbol))
                    return token({"Slice", value.span, {symbolic_types.at(owner).arguments.front()}});
            } else std::visit([&](const auto& node) {
                if constexpr (requires { node.operand; }) {
                    const auto operand = expression(node.operand);
                    using T = std::decay_t<decltype(node)>;
                    if constexpr (std::is_same_v<T, AstNotExpr> || std::is_same_v<T, AstNegateExpr> || std::is_same_v<T, AstBitNotExpr>)
                        if (parameters.contains(operand)) fail("operator on a type parameter requires an explicit proto operation", value.span);
                }
            }, value.kind);
            return {};
        };
        std::function<void(const std::vector<AstStmtId>&)> body = [&](const auto& source) {
            const auto outer = locals;
            for (const auto id : source) std::visit([&](const auto& node) {
                using T = std::decay_t<decltype(node)>;
                if constexpr (std::is_same_v<T, AstVariableStmt>) {
                    check_shadow(node.name, "local", source_.stmt(id).span);
                    const auto type = expression(node.initializer);
                    locals[node.name] = node.type.name == "auto" ? type : token(node.type);
                } else if constexpr (std::is_same_v<T, AstReturnStmt>) {
                    if (node.value) {
                        const auto actual = expression(*node.value);
                        const auto expected = spelling(function.return_type);
                        const auto& returned = source_.expr(*node.value).kind;
                        if (parameters.contains(expected) && (std::holds_alternative<AstIntegerExpr>(returned) || std::holds_alternative<AstFloatExpr>(returned)
                            || std::holds_alternative<AstBoolExpr>(returned) || std::holds_alternative<AstStringExpr>(returned) || std::holds_alternative<AstCharExpr>(returned) || std::holds_alternative<AstNoneExpr>(returned)))
                            fail("a concrete literal cannot satisfy an arbitrary return type parameter", source_.expr(*node.value).span);
                        if ((parameters.contains(actual) || parameters.contains(expected)) && !actual.empty() && actual != expected
                            && !(function.return_type.name == "Optional" && function.return_type.arguments.size() == 1 && spelling(function.return_type.arguments.front()) == actual)
                            && !(symbolic_types.contains(actual) && symbolic_types.at(actual).name == "Optional"))
                            fail("generic return type is not guaranteed by the declaration", source_.expr(*node.value).span);
                    }
                }
                else if constexpr (std::is_same_v<T, AstAssignStmt> || std::is_same_v<T, AstExprStmt>) {
                    if constexpr (std::is_same_v<T, AstAssignStmt>)
                        if (values.contains(node.name)) fail("cannot reassign a comptime parameter", source_.stmt(id).span);
                    (void)expression(node.value);
                }
                else if constexpr (std::is_same_v<T, AstFieldAssignStmt>) {
                    if (const auto* index = std::get_if<AstIndexExpr>(&source_.expr(node.target).kind)) {
                        const auto owner = expression(index->object);
                        if (parameters.contains(owner)) {
                            if (!sequence_bound(owner, "MutableIndexable"))
                                fail("generic indexed assignment requires MutableIndexable[T]", source_.stmt(id).span);
                            (void)expression(index->index);
                            (void)expression(node.value);
                            return;
                        }
                    }
                    (void)expression(node.target);
                    (void)expression(node.value);
                }
                else if constexpr (std::is_same_v<T, AstPointerAssignStmt>) { (void)expression(node.pointer); (void)expression(node.value); }
                else if constexpr (std::is_same_v<T, AstIfStmt>) {
                    if (parameters.contains(expression(node.condition))) fail("generic condition requires bool", source_.expr(node.condition).span);
                    body(node.yes); body(node.no);
                }
                else if constexpr (std::is_same_v<T, AstWhileStmt>) {
                    if (parameters.contains(expression(node.condition))) fail("generic condition requires bool", source_.expr(node.condition).span);
                    body(node.body); body(node.otherwise);
                }
                else if constexpr (std::is_same_v<T, AstForStmt>) {
                    check_shadow(node.name, "loop binding", source_.stmt(id).span);
                    const auto iterable = expression(node.iterable);
                    const auto before = locals;
                    const auto* bound = sequence_bound(iterable, "Iterable");
                    if (!bound && parameters.contains(iterable))
                        fail("generic iteration requires Iterable[T]", source_.stmt(id).span);
                    if (!locals.contains(node.name)) locals[node.name] = bound ? token(bound->arguments.at(0))
                        : symbolic_types.contains(iterable) && (symbolic_types.at(iterable).name == "Array" || symbolic_types.at(iterable).name == "Slice" || symbolic_types.at(iterable).name == "Vec" || symbolic_types.at(iterable).name == alloc::storage.symbol)
                        ? token(symbolic_types.at(iterable).arguments.front()) : token({"i64", source_.stmt(id).span});
                    body(node.body);
                    locals = before;
                    body(node.otherwise);
                }
                else if constexpr (std::is_same_v<T, AstUnsafeStmt> || std::is_same_v<T, AstComptimeStmt>) body(node.body);
                else if constexpr (std::is_same_v<T, AstWithStmt>) {
                    check_shadow(node.name, "with binding", source_.stmt(id).span);
                    const auto before = locals;
                    locals[node.name] = expression(node.context);
                    body(node.body);
                    locals = before;
                }
                else if constexpr (std::is_same_v<T, AstMatchStmt>) {
                    const auto matched = expression(node.value);
                    if (parameters.contains(matched)) fail("generic match requires a concrete sum type shape", source_.expr(node.value).span);
                    const auto before = locals;
                    bool covered_none = false;
                    for (const auto& arm : node.arms) {
                        locals = before;
                        auto bind = [&](const std::string& name, AstNamedType type) {
                            if (name == "_") return;
                            check_shadow(name, "pattern binding", arm.pattern.span);
                            locals[name] = token(std::move(type));
                        };
                        if (symbolic_types.contains(matched)) {
                            const auto subject = symbolic_types.at(matched);
                            if (arm.pattern.kind == AstPattern::Kind::Variant) {
                                for (const auto& enumeration : source_.enums()) if (enumeration.name == subject.name) {
                                    std::map<std::string, AstNamedType> substitution;
                                    for (std::size_t i = 0; i < enumeration.generics.size() && i < subject.arguments.size(); ++i) substitution.emplace(enumeration.generics[i].name, subject.arguments[i]);
                                    for (const auto& variant : enumeration.variants) if (variant.name == arm.pattern.name)
                                        for (std::size_t i = 0; i < variant.fields.size() && i < arm.pattern.fields.size(); ++i) bind(arm.pattern.fields[i], substitute(variant.fields[i].type, substitution));
                                }
                            } else if (arm.pattern.kind == AstPattern::Kind::Binding) {
                                const auto binding = covered_none && subject.name == "Optional" ? subject.arguments.front() : subject;
                                bind(arm.pattern.name, binding);
                                if (covered_none && subject.name == "Optional")
                                    if (const auto* name = std::get_if<AstNameExpr>(&source_.expr(node.value).kind)) locals[name->name] = token(binding);
                            }
                        }
                        body(arm.body);
                        covered_none |= arm.pattern.kind == AstPattern::Kind::None;
                    }
                    locals = before;
                }
            }, source_.stmt(id).kind);
            locals = outer;
        };
        body(function.body);
    }
}
}
