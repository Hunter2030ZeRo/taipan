#include "taipan/semantic/semantic.hpp"

#include <functional>
#include <algorithm>
#include "taipan/support/diagnostic.hpp"
#include "taipan/semantic/generic.hpp"

namespace taipan {

std::string Semantic::function_name(const AstFunction& function) const {
    return function.owner ? ast_.structure(*function.owner).name + "." + function.name : function.name;
}

FunctionSymbol Semantic::signature(const AstFunction& function, AstFunctionId id) {
    FunctionSymbol result{id, {}, resolve_type(function.return_type)};
    if (model_.types.get(result.return_type).kind == TypeKind::Opaque)
        throw DiagnosticError(DiagnosticKind::Semantic, "opaque foreign type is only usable through a pointer", function.return_type.span);
    auto foreign_type = [&](TypeId type, bool result) {
        return model_.types.is_numeric(type) || type == model_.types.boolean()
            || model_.types.get(type).kind == TypeKind::Pointer || (result && type == model_.types.void_type());
    };
    if (function.foreign && !foreign_type(result.return_type, true))
        throw DiagnosticError(DiagnosticKind::Semantic, "external result currently requires a scalar, pointer or None", function.return_type.span);
    std::set<std::string> names;
    for (std::size_t i = 0; i < function.parameters.size(); ++i) {
        const auto& parameter = function.parameters[i];
        if (!names.insert(parameter.name).second)
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate parameter: " + parameter.name, parameter.span);
        const auto type = resolve_type(parameter.type);
        if (model_.types.get(type).kind == TypeKind::Opaque)
            throw DiagnosticError(DiagnosticKind::Semantic, "opaque foreign type is only usable through a pointer", parameter.type.span);
        if (function.foreign && !foreign_type(type, false))
            throw DiagnosticError(DiagnosticKind::Semantic, "external parameter currently requires a scalar or pointer", parameter.type.span);
        if (type == model_.types.void_type())
            throw DiagnosticError(DiagnosticKind::Semantic, "None is only allowed as a return type", parameter.type.span);
        if (self_type_ && parameter.name == "self") {
            if (i != 0)
                throw DiagnosticError(DiagnosticKind::Semantic, "self must be the first method parameter", parameter.span);
            require_type(type, *self_type_, parameter.type.span);
            result.receiver = true;
        }
        result.parameters.push_back(type);
    }
    result.type = model_.types.function_type(result.parameters, result.return_type);
    return result;
}

void Semantic::declarations() {
    auto reserve_name = [&](const std::string& name, Span span) {
        check_import_alias(name, span);
        if (name == "Array" || name == "Slice" || name == "Vec") throw DiagnosticError(DiagnosticKind::Semantic, "reserved type name: " + name, span);
        if (model_.types.named_integer(name))
            throw DiagnosticError(DiagnosticKind::Semantic, "reserved type name: " + name, span);
        if (name == "i32" || name == "i64" || name == "u32" || name == "bool" || name == "None" || name == "Self" || name == "Buffer" || name == "char" || name == "str" || name == "f32" || name == "f64" || name == "Optional")
            throw DiagnosticError(DiagnosticKind::Semantic, "reserved type name: " + name, span);
        if (struct_names_.contains(name) || proto_names_.contains(name) || enum_names_.contains(name))
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate type declaration: " + name, span);
    };
    for (const auto& source : ast_.enums()) {
        reserve_name(source.name, source.span);
        const AstEnumId id{static_cast<std::uint32_t>(model_.enums.size())};
        const auto type = model_.types.nominal_type(TypeKind::Enum, source.name);
        enum_names_.emplace(source.name, id);
        enum_types_.emplace(type, id);
        model_.enums.push_back({id, type, {}});
    }
    for (const auto& source : ast_.structures()) {
        reserve_name(source.name, source.span);
        const AstStructId id{static_cast<std::uint32_t>(model_.structures.size())};
        const auto type = model_.types.nominal_type(TypeKind::Struct, source.name);
        for (const auto& attribute : source.attributes) if (attribute.name == "resource") model_.types.mark_resource(type);
        struct_names_.emplace(source.name, id);
        struct_types_.emplace(type, id);
        model_.structures.push_back({id, type, {}, {}});
    }
    for (const auto& source : ast_.protocols()) {
        reserve_name(source.name, source.span);
        const AstProtoId id{static_cast<std::uint32_t>(model_.protocols.size())};
        const auto type = model_.types.nominal_type(TypeKind::Proto, source.name);
        proto_names_.emplace(source.name, id);
        model_.protocols.push_back({id, type, {}});
    }
    if (generics_) {
        for (const auto& structure : ast_.structures()) for (const auto& attribute : structure.attributes)
            for (const auto argument : attribute.arguments) specialize(argument);
    }
    std::vector<unsigned> layout_state(model_.structures.size());
    std::map<TypeId, unsigned> enum_layout_state;
    std::function<void(AstStructId)> layout = [&](AstStructId id) {
        if (layout_state[id.value] == 2) return;
        const auto& source = ast_.structure(id);
        if (layout_state[id.value] == 1)
            throw DiagnosticError(DiagnosticKind::Semantic, "recursive value struct layout: " + source.name, source.span);
        layout_state[id.value] = 1;
        const auto saved_self = self_type_;
        self_type_ = model_.structures[id.value].type;
        std::set<std::string> members;
        std::vector<TypeId> fields;
        for (const auto& field : source.fields) {
            if (!members.insert(field.name).second)
                throw DiagnosticError(DiagnosticKind::Semantic, "duplicate struct member: " + field.name, field.span);
            const auto type = resolve_type(field.type);
            if (const auto nested = struct_types_.find(type); nested != struct_types_.end()) layout(nested->second);
            enum_layout(type, enum_layout_state, layout, field.type.span);
            if (model_.types.get(type).kind == TypeKind::Slice)
                throw DiagnosticError(DiagnosticKind::Semantic, "Slice field requires aggregate lifetime contracts", field.type.span);
            const bool resource = model_.types.get(*self_type_).resource;
            const bool resource_field = model_.types.is_numeric(type) || type == model_.types.boolean() || type == model_.types.character() || model_.types.get(type).kind == TypeKind::Pointer;
            if (resource ? !resource_field : ((!model_.types.is_copy_value(type) && !model_.types.is_resource(type)) || model_.types.get(type).kind == TypeKind::Pointer))
                throw DiagnosticError(DiagnosticKind::Semantic, resource ? "resource representation requires scalar or pointer fields" : "field requires a scalar or scalar-only value struct", field.type.span);
            fields.push_back(type);
            model_.structures[id.value].fields.push_back({field.name, type, field.span});
        }
        for (const auto method : source.methods) {
            const auto& function = ast_.function(method);
            if (!members.insert(function.name).second)
                throw DiagnosticError(DiagnosticKind::Semantic, "duplicate struct member: " + function.name, function.span);
            model_.structures[id.value].methods.emplace(function.name, method);
        }
        model_.types.set_fields(model_.structures[id.value].type, std::move(fields));
        if (source.fields.empty() && model_.types.get(model_.structures[id.value].type).resource)
            throw DiagnosticError(DiagnosticKind::Semantic, "resource struct requires at least one scalar or pointer field", source.span);
        layout_state[id.value] = 2;
        self_type_ = saved_self;
    };
    for (const auto& structure : model_.structures) layout(structure.id);
    for (const auto& enumeration : model_.enums) enum_layout(enumeration.type, enum_layout_state, layout);
    // Forward references below Box now have complete layouts. Check the
    // enclosing containers too, since Vec cannot byte-copy an owning tree.
    std::set<TypeId> validated;
    const auto validate = [&](auto&& self, TypeId id, Span span) -> void {
        const auto& types = model_.types;
        const auto& type = types.get(id);
        if (type.kind == TypeKind::Struct || type.kind == TypeKind::Enum || !validated.insert(id).second) return;
        if (types.is_box(id) && !types.is_box_payload(type.parameters.front()))
            throw DiagnosticError(DiagnosticKind::Semantic, "Box requires a plain data element or supported owned storage", span);
        if (types.is_vec(id)) {
            const auto element = type.parameters.front();
            if (types.owns_children(element) || (element != types.string() && !types.is_owned_storage(element) && !types.is_copy_value(element)))
                throw DiagnosticError(DiagnosticKind::Semantic, "Vec elements containing managed fields are not supported", span);
        }
        if (type.kind == TypeKind::Array) array_element_type(type.parameters.front(), span);
        for (auto child : type.parameters) self(self, child, span);
    };
    for (const auto& structure : model_.structures)
        for (const auto& field : structure.fields) validate(validate, field.type, field.span);
    for (const auto& enumeration : model_.enums)
        for (const auto& variant : enumeration.variants)
            for (const auto& field : variant.fields) validate(validate, field.type, field.span);
    for (std::size_t index = 0; index < ast_.functions().size(); ++index) {
        const auto& source = ast_.functions()[index];
        self_type_ = source.owner ? std::optional{model_.structures[source.owner->value].type} : std::nullopt;
        const auto name = function_name(source);
        if (!source.owner && (model_.types.named_integer(name) || name == "Array" || name == "Slice" || name == "Vec"))
            throw DiagnosticError(DiagnosticKind::Semantic, "function conflicts with type declaration: " + name, source.span);
        if ((name.starts_with("__taipan_ffi_") || (source.foreign && source.foreign->symbol.starts_with("__taipan_ffi_"))) && (!source.foreign || !source.foreign->bridge))
            throw DiagnosticError(DiagnosticKind::Semantic, "reserved foreign bridge symbol", source.span);
        check_import_alias(name, source.span);
        if (!source.owner && (struct_names_.contains(name) || proto_names_.contains(name) || enum_names_.contains(name) || name == "Optional" || name == "Buffer" || name == "char" || name == "str" || name == "f32" || name == "f64"))
            throw DiagnosticError(DiagnosticKind::Semantic, "function conflicts with type declaration: " + name, source.span);
        auto result = signature(source, AstFunctionId{static_cast<std::uint32_t>(index)});
        if (!source.owner && name == "main") {
            if (result.return_type != model_.types.void_type())
                throw DiagnosticError(DiagnosticKind::Semantic, "main must explicitly return None", source.return_type.span);
            if (!result.parameters.empty())
                throw DiagnosticError(DiagnosticKind::Semantic, "main returning None must not take parameters", source.span);
        }
        if (!functions_.emplace(name, std::move(result)).second)
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate function: " + name, source.span);
    }
    std::map<std::string, const FunctionSymbol*> external_symbols;
    for (const auto& [name, signature] : functions_) {
        (void)name;
        const auto& source = ast_.function(signature.id);
        if (!source.foreign) continue;
        const auto [previous, inserted] = external_symbols.emplace(source.foreign->symbol, &signature);
        if (!inserted && (previous->second->parameters != signature.parameters || previous->second->return_type != signature.return_type))
            throw DiagnosticError(DiagnosticKind::Semantic, "conflicting external declarations for symbol: " + source.foreign->symbol, source.span);
    }
    for (auto& proto : model_.protocols) {
        const auto& source = ast_.protocol(proto.id);
        if (!source.attributes.empty())
            throw DiagnosticError(DiagnosticKind::Semantic, "proto refinement attributes are not implemented", source.attributes[0].span);
        self_type_ = proto.self_type;
        std::set<std::string> names;
        for (const auto& requirement : source.requirements) {
            if (!names.insert(requirement.name).second)
                throw DiagnosticError(DiagnosticKind::Semantic, "duplicate proto requirement: " + requirement.name, requirement.span);
            proto.requirements.push_back({requirement.name, signature(requirement, {}), requirement.span});
        }
    }
    self_type_.reset();
    for (const auto& structure : model_.structures) {
        std::set<AstProtoId> followed;
        bool resource = false;
        for (const auto& attribute : ast_.structure(structure.id).attributes) {
            if (attribute.name == "resource") {
                if (resource || attribute.arguments.size() != 1)
                    throw DiagnosticError(DiagnosticKind::Semantic, "resource requires exactly one release function", attribute.span);
                resource = true;
                const auto& expression = ast_.expr(attribute.arguments.front());
                const auto* name = std::get_if<AstNameExpr>(&expression.kind);
                const auto found = name ? functions_.find(name->name) : functions_.end();
                if (found == functions_.end()) throw DiagnosticError(DiagnosticKind::Semantic, "resource requires a known release function", expression.span);
                const auto& signature = found->second;
                const auto& declaration = ast_.function(signature.id);
                if (declaration.owner || declaration.foreign || !declaration.generics.empty() || signature.return_type != model_.types.void_type()
                    || signature.parameters != std::vector<TypeId>{structure.type} || declaration.name == "main")
                    throw DiagnosticError(DiagnosticKind::Semantic, "release function must be a top-level function taking the resource struct and returning None", expression.span);
                model_.types.set_releaser(structure.type, signature.id);
                model_.expressions.emplace(attribute.arguments.front(), ExpressionInfo{signature.type, {}, signature.id});
                continue;
            }
            if (attribute.name != "follows")
                throw DiagnosticError(DiagnosticKind::Semantic, "unsupported struct attribute: " + attribute.name, attribute.span);
            if (attribute.arguments.empty())
                throw DiagnosticError(DiagnosticKind::Semantic, "follows requires a proto name", attribute.span);
            for (const auto argument : attribute.arguments) {
                const auto& expr = ast_.expr(argument);
                const auto* name = std::get_if<AstNameExpr>(&expr.kind);
                if (!name || !proto_names_.contains(name->name))
                    throw DiagnosticError(DiagnosticKind::Semantic, "follows requires a known proto name", expr.span);
                const auto proto_id = proto_names_.at(name->name);
                if (!followed.insert(proto_id).second)
                    throw DiagnosticError(DiagnosticKind::Semantic, "duplicate proto conformance: " + name->name, expr.span);
                const auto& proto = model_.protocols[proto_id.value];
                model_.expressions.emplace(argument, ExpressionInfo{proto.self_type, {}, {}});
                for (const auto& requirement : proto.requirements) {
                    const auto method = structure.methods.find(requirement.name);
                    if (method == structure.methods.end())
                        throw DiagnosticError(DiagnosticKind::Semantic,
                            "missing proto requirement: " + name->name + "." + requirement.name, attribute.span);
                    const auto& actual_source = ast_.function(method->second);
                    const auto& actual = functions_.at(function_name(actual_source));
                    auto substitute = [&](TypeId type) { return type == proto.self_type ? structure.type : type; };
                    bool matches = actual.receiver == requirement.signature.receiver
                                && actual.parameters.size() == requirement.signature.parameters.size()
                                && actual.return_type == substitute(requirement.signature.return_type);
                    if (matches) {
                        for (std::size_t i = 0; i < actual.parameters.size(); ++i)
                            matches &= actual.parameters[i] == substitute(requirement.signature.parameters[i]);
                    }
                    if (!matches)
                        throw DiagnosticError(DiagnosticKind::Semantic,
                            "proto signature mismatch: " + name->name + "." + requirement.name, actual_source.span);
                }
                model_.conformances.push_back({structure.type, ProtoId{proto_id.value}});
            }
        }
    }
}

std::optional<TypeId> Semantic::member_owner(AstExprId id) {
    if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(id).kind);
        name && !locals_.contains(name->name)) {
        if (const auto found = struct_names_.find(name->name); found != struct_names_.end())
            return model_.structures[found->second.value].type;
    }
    return known_type(id);
}

const FunctionSymbol* Semantic::member_function(const AstMemberExpr& member) {
    const auto owner = member_owner(member.object);
    if (!owner) return nullptr;
    const auto found = struct_types_.find(*owner);
    if (found == struct_types_.end()) return nullptr;
    const auto& structure = model_.structures[found->second.value];
    if (!structure.methods.contains(member.name)) return nullptr;
    return &functions_.at(ast_.structure(structure.id).name + "." + member.name);
}

std::optional<FieldPlaceInfo> Semantic::field_place(AstExprId id) const {
    const auto& info = model_.expressions.at(id);
    if (info.symbol) return FieldPlaceInfo{*info.symbol, info.type, {}};
    if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(id).kind); member && info.field) {
        auto root = field_place(member->object);
        if (root) root->fields.push_back(*info.field);
        return root;
    }
    return {};
}

void Semantic::receiver_effects() {
    std::vector<std::vector<AstExprId>> calls(model_.functions.size());
    std::set<SymbolId> captures;
    for (auto& function : model_.functions) {
        const auto& source = ast_.function(function.id);
        for (std::size_t i = 0; i < source.parameters.size(); ++i)
            if (source.parameters[i].capture) captures.insert(function.parameters[i].symbol);
        const auto& signature = functions_.at(function_name(source));
        const auto receiver = signature.receiver
            ? std::optional{function.parameters.front().symbol} : std::nullopt;
        std::function<void(AstExprId)> visit_expression = [&](AstExprId id) {
            const auto& kind = ast_.expr(id).kind;
            if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
                calls[function.id.value].push_back(id);
                if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(call->callee).kind))
                    if (model_.expressions.at(call->callee).receiver_call) visit_expression(member->object);
                for (const auto arg : call->arguments) visit_expression(arg);
            } else if (const auto* member = std::get_if<AstMemberExpr>(&kind)) visit_expression(member->object);
            else if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) {
                visit_expression(binary->lhs); visit_expression(binary->rhs);
            } else if (const auto* negated = std::get_if<AstNotExpr>(&kind)) visit_expression(negated->operand);
            else if (const auto* test = std::get_if<AstIsNoneExpr>(&kind)) visit_expression(test->operand);
            else if (const auto* propagation = std::get_if<AstPropagateExpr>(&kind)) visit_expression(propagation->operand);
            else if (const auto* pointer = std::get_if<AstAddressExpr>(&kind)) visit_expression(pointer->operand);
            else if (const auto* pointer = std::get_if<AstDereferenceExpr>(&kind)) visit_expression(pointer->operand);
            else if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) visit_expression(unary->operand);
            else if (const auto* unary = std::get_if<AstBitNotExpr>(&kind)) visit_expression(unary->operand);
            else if (const auto* index = std::get_if<AstIndexExpr>(&kind)) { visit_expression(index->object); visit_expression(index->index); }
            else if (const auto* array = std::get_if<AstArrayExpr>(&kind)) { for (const auto element : array->elements) visit_expression(element); }
            else if (const auto* slice = std::get_if<AstSliceExpr>(&kind)) {
                visit_expression(slice->object);
                for (const auto item : {slice->start, slice->stop, slice->step}) if (item) visit_expression(*item);
            }
        };
        std::function<void(const std::vector<AstStmtId>&)> visit = [&](const auto& body) {
            for (const auto id : body) {
                const auto& kind = ast_.stmt(id).kind;
                if (const auto* region = std::get_if<AstUnsafeStmt>(&kind)) visit(region->body);
                else if (const auto* guard = std::get_if<AstWithStmt>(&kind)) { visit_expression(guard->context); visit(guard->body); }
                else if (const auto* store = std::get_if<AstPointerAssignStmt>(&kind)) { visit_expression(store->pointer); visit_expression(store->value); }
                else if (const auto* variable = std::get_if<AstVariableStmt>(&kind)) visit_expression(variable->initializer);
                else if (const auto* assign = std::get_if<AstAssignStmt>(&kind)) {
                    function.mutates_receiver |= receiver == model_.assignments.at(id).symbol;
                    visit_expression(assign->value);
                } else if (const auto* assign = std::get_if<AstFieldAssignStmt>(&kind)) {
                    if (const auto field = model_.field_assignments.find(id); field != model_.field_assignments.end())
                        function.mutates_receiver |= receiver == field->second.root;
                    visit_expression(assign->target);
                    visit_expression(assign->value);
                } else if (const auto* expr = std::get_if<AstExprStmt>(&kind)) visit_expression(expr->value);
                else if (const auto* returned = std::get_if<AstReturnStmt>(&kind)) {
                    if (returned->value) visit_expression(*returned->value);
                } else if (const auto* branch = std::get_if<AstIfStmt>(&kind)) {
                    visit_expression(branch->condition); visit(branch->yes); visit(branch->no);
                } else if (const auto* loop = std::get_if<AstWhileStmt>(&kind)) {
                    visit_expression(loop->condition); visit(loop->body); visit(loop->otherwise);
                } else if (const auto* match = std::get_if<AstMatchStmt>(&kind)) {
                    visit_expression(match->value);
                    for (const auto& arm : match->arms) visit(arm.body);
                } else if (const auto* loop = std::get_if<AstForStmt>(&kind)) {
                    if (const auto assigned = model_.assignments.find(id); assigned != model_.assignments.end())
                        function.mutates_receiver |= receiver == assigned->second.symbol;
                    if (model_.array_iterations.contains(loop->iterable)) visit_expression(loop->iterable);
                    else for (const auto arg : model_.ranges.at(loop->iterable).arguments) visit_expression(arg);
                    visit(loop->body); visit(loop->otherwise);
                }
            }
        };
        visit(source.body);
    }
    bool changed;
    do {
        changed = false;
        for (auto& function : model_.functions) {
            if (function.mutates_receiver || !functions_.at(function_name(ast_.function(function.id))).receiver) continue;
            for (const auto id : calls[function.id.value]) {
                const auto& call = std::get<AstCallExpr>(ast_.expr(id).kind);
                const auto& callee = model_.expressions.at(call.callee);
                if (!callee.receiver_call || !callee.function || !model_.functions.at(callee.function->value).mutates_receiver) continue;
                const auto place = field_place(std::get<AstMemberExpr>(ast_.expr(call.callee).kind).object);
                if (place && place->root == function.parameters.front().symbol) {
                    function.mutates_receiver = true; changed = true; break;
                }
            }
        }
    } while (changed);
    for (auto& function : model_.functions)
        if (function.mutates_receiver) function.parameters.front().access = AccessMode::InOut;
    for (const auto& list : calls) for (const auto id : list) {
        const auto& call = std::get<AstCallExpr>(ast_.expr(id).kind);
        const auto& callee = model_.expressions.at(call.callee);
        if (!callee.receiver_call || !callee.function || !model_.functions.at(callee.function->value).mutates_receiver) continue;
        const auto object = std::get<AstMemberExpr>(ast_.expr(call.callee).kind).object;
        const auto place = field_place(object);
        if (!place)
            throw DiagnosticError(DiagnosticKind::Semantic, "mutating method requires a local or parameter receiver", ast_.expr(object).span);
        if (captures.contains(place->root))
            throw DiagnosticError(DiagnosticKind::Semantic, "lambda captures are read-only", ast_.expr(object).span);
        if (read_guards_.contains(place->root))
            throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", ast_.expr(object).span);
        model_.receiver_writes.emplace(id, *place);
    }
    auto check_overlapping = [&](const FieldPlaceInfo& target, AstExprId expression) {
        std::function<void(AstExprId)> check = [&](AstExprId nested) {
            if (const auto found = model_.receiver_writes.find(nested); found != model_.receiver_writes.end()) {
                const auto& other = found->second;
                const auto length = std::min(target.fields.size(), other.fields.size());
                if (target.root == other.root && std::equal(target.fields.begin(), target.fields.begin() + length, other.fields.begin()))
                    throw DiagnosticError(DiagnosticKind::Semantic, "overlapping receiver mutation during argument evaluation", ast_.expr(nested).span);
            }
            const auto& kind = ast_.expr(nested).kind;
            if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
                if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(call->callee).kind))
                    if (model_.expressions.at(call->callee).receiver_call) check(member->object);
                for (const auto arg : call->arguments) check(arg);
            } else if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) { check(binary->lhs); check(binary->rhs); }
            else if (const auto* member = std::get_if<AstMemberExpr>(&kind)) check(member->object);
            else if (const auto* negated = std::get_if<AstNotExpr>(&kind)) check(negated->operand);
            else if (const auto* test = std::get_if<AstIsNoneExpr>(&kind)) check(test->operand);
            else if (const auto* propagation = std::get_if<AstPropagateExpr>(&kind)) check(propagation->operand);
            else if (const auto* pointer = std::get_if<AstAddressExpr>(&kind)) check(pointer->operand);
            else if (const auto* pointer = std::get_if<AstDereferenceExpr>(&kind)) check(pointer->operand);
            else if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) check(unary->operand);
            else if (const auto* unary = std::get_if<AstBitNotExpr>(&kind)) check(unary->operand);
            else if (const auto* index = std::get_if<AstIndexExpr>(&kind)) { check(index->object); check(index->index); }
            else if (const auto* array = std::get_if<AstArrayExpr>(&kind)) { for (const auto element : array->elements) check(element); }
            else if (const auto* slice = std::get_if<AstSliceExpr>(&kind)) {
                check(slice->object);
                for (const auto item : {slice->start, slice->stop, slice->step}) if (item) check(*item);
            }
        };
        check(expression);
    };
    for (const auto& [id, target] : model_.receiver_writes) {
        for (const auto arg : std::get<AstCallExpr>(ast_.expr(id).kind).arguments) check_overlapping(target, arg);
    }
    for (const auto& [id, assignment] : model_.array_assignments) {
        auto target = model_.field_assignments.at(id);
        for (const auto& projection : assignment.projections) {
            if (projection.index) break;
            target.fields.push_back(projection.field);
        }
        for (const auto& projection : assignment.projections)
            if (projection.index) check_overlapping(target, *projection.index);
    }
}

}
