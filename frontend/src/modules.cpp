#include "taipan/modules.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/symbols.hpp"
#include "taipan/semantic/hosted.hpp"
#include "concurrent.hpp"
#include "time.hpp"
#include "sync.hpp"
#include "collections.hpp"
#include "math.hpp"
#include "mem.hpp"
#include "statistics.hpp"
#include "ptr.hpp"
#include "bits.hpp"
#include "alloc.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <sstream>

namespace taipan {
static SourceLocation locate_span(const SourceMap& map, Span span, std::string* excerpt = nullptr) {
    for (const auto& source : map.files)
        if (span.start >= source.base && span.start <= source.base + source.text.size())
            return SourceLocation::at(source.path, source.text, span.start - source.base, excerpt);
    return {};
}
SourceLocation SourceMap::locate(Span span) const { return locate_span(*this, span); }
void SourceMap::annotate(DiagnosticError& error) const {
    if (!error.location && !files.empty()) error.location = locate_span(*this, error.span, &error.excerpt);
}
bool SourceMap::primary(Span span) const { return !files.empty() && span.start <= files.front().text.size(); }

ModuleResolver file_module_resolver(std::string source_path, std::vector<std::string> search_paths,
                                    std::vector<ModuleLookup>* trace, ModuleOverlay overlay) {
    namespace fs = std::filesystem;
    std::vector<fs::path> roots{source_path.empty() ? fs::current_path() : fs::absolute(source_path).parent_path()};
    for (const auto& path : search_paths) roots.push_back(fs::absolute(path));
    return [roots = std::move(roots), trace, overlay = std::move(overlay)](const ModuleRequest& request) -> ModuleSource {
        auto relative = request.module;
        std::replace(relative.begin(), relative.end(), '.', fs::path::preferred_separator);
        auto lookup = [&](const fs::path& path) -> std::optional<ModuleSource> {
            std::error_code error;
            if (overlay) {
                const auto candidate = fs::weakly_canonical(path, error);
                if (!error) {
                    if (auto text = overlay(candidate.string())) {
                        if (trace) trace->push_back({request.importer, path.string(), candidate.string()});
                        return ModuleSource{candidate.string(), std::move(*text)};
                    }
                }
            }
            if (!fs::is_regular_file(path, error)) {
                if (trace) trace->push_back({request.importer, path.string(), {}});
                return {};
            }
            const auto resolved = fs::canonical(path, error);
            if (error) throw DiagnosticError(DiagnosticKind::Semantic, "cannot resolve module '" + request.module + "': " + error.message(), request.span);
            const auto identity = resolved.string();
            if (trace) trace->push_back({request.importer, path.string(), identity});
            std::ifstream input(identity, std::ios::binary);
            if (!input) throw DiagnosticError(DiagnosticKind::Semantic, "cannot read module: " + identity, request.span);
            return ModuleSource{identity, std::string(std::istreambuf_iterator<char>(input), {})};
        };
        for (const auto& root : roots)
            if (auto source = lookup(root / (relative + ".tp"))) return std::move(*source);
#ifdef TAIPAN_STD_SOURCE_DIR
        if (request.module.starts_with("std."))
            if (auto source = lookup(fs::path(TAIPAN_STD_SOURCE_DIR) / (relative.substr(4) + ".tp")))
                return std::move(*source);
#endif
        throw DiagnosticError(DiagnosticKind::Semantic, "cannot find module '" + request.module + "' (expected " + relative + ".tp on the module search path)", request.span);
    };
}

namespace {
Span shifted(Span span, std::size_t base) { return {span.start + base, span.end + base}; }
void shift_type(AstNamedType& type, std::size_t base) {
    type.span = shifted(type.span, base);
    for (auto& argument : type.arguments) shift_type(argument, base);
}
void shift_generics(std::vector<AstGenericParameter>& parameters, std::size_t base) {
    for (auto& parameter : parameters) {
        parameter.span = shifted(parameter.span, base);
        if (parameter.bound) shift_type(*parameter.bound, base);
    }
}
void shift_attributes(std::vector<AstAttribute>& attributes, std::size_t base) { for (auto& item : attributes) item.span = shifted(item.span, base); }
void shift_fields(std::vector<AstField>& fields, std::size_t base) {
    for (auto& field : fields) { field.span = shifted(field.span, base); shift_type(field.type, base); }
}
void shift_function(AstFunction& function, std::size_t base) {
    function.span = shifted(function.span, base);
    shift_type(function.return_type, base);
    for (auto& parameter : function.parameters) { parameter.span = shifted(parameter.span, base); shift_type(parameter.type, base); }
    shift_attributes(function.attributes, base);
    shift_generics(function.generics, base);
}
Ast relocate(const Ast& source, std::size_t base, const std::string& path) {
    Ast result;
    result.has_comptime = source.has_comptime;
    result.comptime = source.comptime;
    for (auto value : source.expressions()) {
        value.span = shifted(value.span, base);
        if (auto* lambda = std::get_if<AstLambdaExpr>(&value.kind))
            for (auto& parameter : lambda->parameters) parameter.span = shifted(parameter.span, base);
        if (auto* applied = std::get_if<AstTypeApplyExpr>(&value.kind)) for (auto& type : applied->arguments) shift_type(type, base);
        (void)result.add_expr(std::move(value));
    }
    for (auto statement : source.statements()) {
        statement.span = shifted(statement.span, base);
        if (auto* variable = std::get_if<AstVariableStmt>(&statement.kind)) shift_type(variable->type, base);
        if (auto* match = std::get_if<AstMatchStmt>(&statement.kind)) for (auto& arm : match->arms) {
            arm.span = shifted(arm.span, base); arm.pattern.span = shifted(arm.pattern.span, base);
        }
        (void)result.add_stmt(std::move(statement));
    }
    for (auto value : source.functions()) { shift_function(value, base); (void)result.add_function(std::move(value)); }
    for (auto value : source.structures()) {
        value.span = shifted(value.span, base); shift_fields(value.fields, base); shift_generics(value.generics, base); shift_attributes(value.attributes, base);
        result.add_struct(std::move(value));
    }
    for (auto value : source.enums()) {
        value.span = shifted(value.span, base); shift_generics(value.generics, base);
        for (auto& variant : value.variants) { variant.span = shifted(variant.span, base); shift_fields(variant.fields, base); }
        result.add_enum(std::move(value));
    }
    for (auto value : source.protocols()) {
        value.span = shifted(value.span, base); shift_generics(value.generics, base); shift_attributes(value.attributes, base);
        for (auto& requirement : value.requirements) shift_function(requirement, base);
        result.add_proto(std::move(value));
    }
    for (auto value : source.imports) { value.span = shifted(value.span, base); value.source_path = path == "<memory>" ? "" : path; result.imports.push_back(std::move(value)); }
    for (auto value : source.module_imports) {
        value.span = shifted(value.span, base);
        for (auto& name : value.names) name.span = shifted(name.span, base);
        result.module_imports.push_back(std::move(value));
    }
    return result;
}

struct Namespace;
struct Binding {
    std::string symbol;
    std::shared_ptr<Namespace> space;
    std::optional<std::string> constant;
    bool comptime{};
};
struct Namespace {
    std::string label;
    bool virtual_space{};
    std::map<std::string, Binding> members;
    bool sealed{};

    const Binding& member(const std::string& name, Span span, std::string_view module = {}) const {
        if (const auto found = members.find(name); found != members.end()) return found->second;
        if (sealed) module = label;
        auto message = module.empty() ? "module namespace" : "module '" + std::string(module) + "'";
        message += " has no member '" + name + "'";
        if (sealed && label == concurrent::module && name == time::sleep_ms.name())
            message += " (import it from std.time)";
        throw DiagnosticError(DiagnosticKind::Semantic, message, span);
    }
};
struct Unit {
    Ast ast;
    std::string identity, prefix;
    std::shared_ptr<Namespace> space;
    std::set<std::string> foreign_aliases;
    bool loading{true};
};
std::vector<std::string> components(std::string_view name) {
    std::vector<std::string> result;
    std::size_t start = 0;
    for (;;) {
        const auto dot = name.find('.', start);
        result.emplace_back(name.substr(start, dot == std::string_view::npos ? name.size() - start : dot - start));
        if (dot == std::string_view::npos) return result;
        start = dot + 1;
    }
}
std::string qualified(const Unit& unit, std::string_view name) {
    if (!unit.prefix.empty()) return unit.prefix + "." + std::string(name);
    // A declaration in the entry module can shadow the prelude locally, but
    // must not change what Result or Vec means inside an imported module.
    if ((name == "Result" || name == "Vec" || name == "Sized" || name == "Indexable"
         || name == "MutableIndexable" || name == "Iterable") && !unit.ast.module_imports.empty())
        return "__taipan_module_0." + std::string(name);
    return std::string(name);
}

void bind_import(Namespace& space, const std::string& name, Binding value, Span span) {
    const auto found = space.members.find(name);
    if (found == space.members.end()) { space.members.emplace(name, std::move(value)); return; }
    auto& previous = found->second;
    if (!value.space && !previous.space && value.symbol == previous.symbol && value.constant == previous.constant) return;
    if (value.space && previous.space) {
        if (value.space == previous.space) return;
        if (value.space->virtual_space || previous.space->virtual_space) {
            auto target = previous.space->virtual_space ? value.space : previous.space;
            auto source = previous.space->virtual_space ? previous.space : value.space;
            if (target->sealed) {
                for (const auto& [child, binding] : source->members) {
                    const auto member = target->members.find(child);
                    if (!binding.space || member == target->members.end() || member->second.space != binding.space)
                        throw DiagnosticError(DiagnosticKind::Semantic, "cannot extend standard module: " + target->label, span);
                }
            }
            for (const auto& [child, binding] : source->members) bind_import(*target, child, binding, span);
            previous.space = std::move(target);
            return;
        }
    }
    throw DiagnosticError(DiagnosticKind::Semantic, "conflicting module/import binding: " + name, span);
}

struct Composer {
    const ForeignResolver& foreign;
    const ModuleOptions& options;
    SourceMap& sources;
    std::vector<std::unique_ptr<Unit>> units;
    std::map<std::string, std::size_t> identities;
    std::vector<std::string> stack;
    Ast output;
    std::map<std::string, std::shared_ptr<Namespace>> standard_spaces{};
    std::vector<std::size_t> initialization_order{};

    std::shared_ptr<Namespace> imported_space(const AstModuleImport& item, const Unit& current) {
        if (item.module == "core") {
            auto& space = standard_spaces[item.module];
            if (!space) {
                space = std::make_shared<Namespace>(Namespace{item.module, false, {}, true});
                for (const auto child : {ptr::module, mem::module}) {
                    auto nested = item;
                    nested.module = child;
                    const auto name = std::string(child.substr(child.find('.') + 1));
                    space->members.emplace(name, Binding{{}, imported_space(nested, current), {}});
                }
            }
            return space;
        }
        // An explicit import (including an alias) and the prelude must
        // denote the same type across module boundaries.
        static constexpr ModuleExport vec_exports[]{{"Vec", "Vec"}, {"vector", "Vec"}};
        static constexpr ModuleExport sequence_exports[]{
            {"Sized", "Sized"}, {"Indexable", "Indexable"},
            {"MutableIndexable", "MutableIndexable"}, {"Iterable", "Iterable"}};
        std::span<const ModuleExport> exports;
        if (item.module == "std.vec") exports = vec_exports;
        if (item.module == "std.sequence") exports = sequence_exports;
        if (item.module == alloc::module) exports = alloc::exports;
        if (item.module == ptr::module) exports = ptr::exports;
        if (item.module == bits::module) exports = bits::exports;
        if (item.module == concurrent::module) exports = concurrent::exports;
        if (item.module == sync::module) exports = sync::exports;
        if (item.module == collections::module) exports = collections::exports;
        if (item.module == "std.timer")
            throw DiagnosticError(DiagnosticKind::Semantic, "use std.time instead of std.timer", item.span);
        if (item.module == mem::module) exports = mem::exports;
        if (item.module == math::module) exports = math::exports;
        if (item.module == statistics::module) exports = statistics::exports;
        const auto hosted = hosted_module(item.module);
        if (!exports.empty() || !hosted.empty()) {
            auto& space = standard_spaces[item.module];
            if (!space) {
                space = std::make_shared<Namespace>(Namespace{item.module, false, {}, true});
                for (const auto& member : exports)
                    space->members.emplace(member.name, Binding{member.symbol, {}, {}});
                for (const auto& fn : hosted)
                    space->members.emplace(fn.name(), Binding{std::string(fn.symbol), {}, {}});
            }
            return space;
        }
        if (!options.resolver) throw DiagnosticError(DiagnosticKind::Semantic, "module import requires a host-provided source resolver", item.span);
        const auto target = load(options.resolver({item.module, current.identity, item.span}), item.span);
        return units[target]->space;
    }

    std::size_t load(ModuleSource source, Span import_span) {
        if (const auto found = identities.find(source.identity); found != identities.end()) {
            if (units[found->second]->loading) {
                std::string chain;
                for (const auto& path : stack) chain += path + " -> ";
                throw DiagnosticError(DiagnosticKind::Semantic, "cyclic module import: " + chain + source.identity, import_span);
            }
            return found->second;
        }
        const auto id = units.size();
        if (source.identity.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "module resolver returned an empty identity", import_span);
        const auto base = sources.files.empty() ? 0 : sources.files.back().base + sources.files.back().text.size() + 1;
        sources.files.push_back({source.identity, source.text, base});
        auto unit = std::make_unique<Unit>();
        unit->identity = source.identity;
        unit->prefix = id ? "__taipan_module_" + std::to_string(id) : "";
        unit->space = std::make_shared<Namespace>(Namespace{source.identity, false, {}});
        identities.emplace(source.identity, id);
        units.push_back(std::move(unit));
        auto& current = *units[id];
        stack.push_back(current.identity);
        try {
            auto parsed = options.parse ? options.parse(source.text) : Parser(Lexer(source.text).lex()).parse();
            current.ast = relocate(parsed, base, source.identity);
        }
        catch (DiagnosticError& error) { error.span = shifted(error.span, base); throw; }
        for (const auto& item : current.ast.imports) current.foreign_aliases.insert(item.alias);
        resolve_imports(current.ast, foreign);
        if (id == 0 && current.ast.module_imports.empty() && current.ast.comptime.empty()) {
            initialization_order.push_back(id);
            current.loading = false;
            stack.pop_back();
            return id;
        }
        declarations(current);
        for (const auto& item : current.ast.module_imports) {
            const auto target = imported_space(item, current);
            if (!item.names.empty()) {
                for (const auto& name : item.names)
                    bind_import(*current.space, name.alias, target->member(name.name, name.span, item.module), name.span);
            } else if (!item.alias.empty()) bind_import(*current.space, item.alias, {{}, target, {}}, item.span);
            else {
                auto names = components(item.module);
                Binding binding{{}, target, {}};
                for (std::size_t i = names.size(); i-- > 1;) {
                    auto parent = std::make_shared<Namespace>(Namespace{names[i - 1], true, {}});
                    parent->members.emplace(names[i], std::move(binding)); binding = {{}, parent, {}};
                }
                bind_import(*current.space, names.front(), std::move(binding), item.span);
            }
        }
        initialization_order.push_back(id);
        current.loading = false;
        stack.pop_back();
        return id;
    }

    void declarations(Unit& unit) {
        for (const auto& name : unit.foreign_aliases)
            unit.space->members.emplace(name, Binding{{}, std::make_shared<Namespace>(Namespace{name, false, {}}), {}});
        auto declaration = [&](std::string name, Span span, std::optional<std::string> constant = {}, bool comptime = false) {
            if (name.starts_with("__taipan_module_")) throw DiagnosticError(DiagnosticKind::Semantic, "reserved module implementation name", span);
            if (unit.foreign_aliases.contains(name)) throw DiagnosticError(DiagnosticKind::Semantic, "import alias cannot be shadowed: " + name, span);
            auto names = components(name);
            auto space = unit.space;
            for (std::size_t i = 0; i + 1 < names.size(); ++i) {
                auto& binding = space->members[names[i]];
                if (!binding.space) {
                    if (!binding.symbol.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "import alias cannot be shadowed: " + names[i], span);
                    binding.space = std::make_shared<Namespace>(Namespace{names[i], false, {}});
                }
                space = binding.space;
            }
            // Duplicate declarations retain the existing semantic diagnostics.
            space->members.try_emplace(names.back(), Binding{qualified(unit, name), {}, std::move(constant), comptime});
        };
        auto nominal = [&](const auto& value) {
            if (find_builtin(value.name) == BuiltinId::IntegerConvert || value.name == "Array" || value.name == "Slice"
                || (value.name == "Vec" && qualified(unit, value.name) == "Vec")
                || value.name == "bool" || value.name == "char" || value.name == "str" || value.name == "Buffer" || value.name == "Optional" || value.name == "None" || value.name == "Self" || value.name == "f32" || value.name == "f64")
                throw DiagnosticError(DiagnosticKind::Semantic, "reserved type name: " + value.name, value.span);
            declaration(value.name, value.span);
        };
        for (const auto id : unit.ast.comptime) {
            const auto& statement = unit.ast.stmt(id);
            if (const auto* variable = std::get_if<AstVariableStmt>(&statement.kind))
                declaration(variable->name, statement.span, {}, true);
        }
        for (const auto& value : unit.ast.structures()) nominal(value);
        for (const auto& value : unit.ast.enums()) nominal(value);
        for (const auto& value : unit.ast.protocols()) nominal(value);
        for (const auto& value : unit.ast.functions()) if (!value.owner) {
            if (find_builtin(value.name) == BuiltinId::IntegerConvert || value.name == "Array" || value.name == "Slice" || value.name == "Vec")
                throw DiagnosticError(DiagnosticKind::Semantic, "function conflicts with type declaration: " + value.name, value.span);
            declaration(value.name, value.span);
        }
        for (const auto& value : unit.ast.foreign_types) declaration(value.name, value.span);
        for (const auto& value : unit.ast.foreign_unsupported) declaration(value.name, value.span);
        for (const auto& value : unit.ast.foreign_constants) declaration(value.name, value.span, value.text);
        for (const auto& name : unit.foreign_aliases)
            if (const auto found = unit.space->members.find(name); found != unit.space->members.end() && !found->second.space)
                throw DiagnosticError(DiagnosticKind::Semantic, "import alias cannot be shadowed: " + name, {});
    }

    struct LambdaBinding {
        AstExprId initializer;
        std::set<std::string> captures;
    };
    struct Scope {
        std::set<std::string> locals, parameters;
        std::map<std::string, LambdaBinding> lambdas;
        const Scope* outer{};
        std::map<std::string, Span>* captures{};
    };
    static std::string snapshot(Span origin, const std::string& name) {
        // '$' is unavailable in source identifiers. A leading underscore
        // keeps compiler-generated bindings out of unused-local diagnostics.
        return "_$capture" + std::to_string(origin.start) + "_" + name;
    }
    void local(const Unit& unit, Scope& scope, const std::string& name, Span span) {
        if (unit.foreign_aliases.contains(name)) throw DiagnosticError(DiagnosticKind::Semantic, "import alias cannot be shadowed: " + name, span);
        if (scope.lambdas.contains(name)) throw DiagnosticError(DiagnosticKind::Semantic, "cannot rebind a lambda: " + name, span);
        scope.locals.insert(name);
    }
    struct Resolved { Binding binding; std::vector<std::string> members; };
    std::optional<Resolved> resolve(const Unit& unit, std::string_view name, const std::set<std::string>& shadowed, Span span) {
        const auto names = components(name);
        if (shadowed.contains(names.front())) return {};
        const auto first = unit.space->members.find(names.front());
        if (first == unit.space->members.end()) return {};
        auto binding = first->second;
        std::size_t i = 1;
        while (i < names.size() && binding.space) {
            binding = binding.space->member(names[i++], span);
        }
        return Resolved{std::move(binding), {names.begin() + i, names.end()}};
    }
    AstExprId reference(const Resolved& found, Span span) {
        AstExprKind kind = AstNameExpr{found.binding.symbol};
        if (found.binding.constant) kind = AstIntegerExpr{*found.binding.constant};
        else if (const auto* literal = math::literal(found.binding.symbol)) kind = AstFloatExpr{literal};
        auto value = output.add_expr({std::move(kind), span});
        for (const auto& member : found.members) value = output.add_expr({AstMemberExpr{value, member}, span});
        return value;
    }
    // Before import resolution, data[i].field and Type[T].Variant have
    // identical syntax. Only the resolved declaration distinguishes them.
    AstExprId data_access(const Unit& unit, const Resolved& found, const std::vector<AstNamedType>& arguments,
                          const Scope& scope, Span span) {
        const auto object = reference(found, span);
        if (arguments.empty()) return object;
        if (arguments.size() != 1) throw DiagnosticError(DiagnosticKind::Semantic, "expected a single index", span);
        const auto index = type(unit, arguments.front(), scope);
        if (!index.arguments.empty() || index.pointers || index.array_length)
            throw DiagnosticError(DiagnosticKind::Semantic, "expected an index expression", index.span);
        const auto id = index.value_expr ? *index.value_expr : output.add_expr({AstNameExpr{index.name}, index.span});
        return output.add_expr({AstIndexExpr{object, id}, span});
    }
    AstNamedType type(const Unit& unit, AstNamedType value, const Scope& scope) {
        if (const auto found = resolve(unit, value.name, scope.parameters, value.span)) {
            if (found->binding.comptime) {
                if (scope.locals.contains(value.name)) return value;
                if (value.pointers) throw DiagnosticError(DiagnosticKind::Semantic, "a comptime value is not a pointer type", value.span);
                if (!found->members.empty() || !value.arguments.empty()) {
                    AstNamedType argument{"", value.span};
                    argument.value_expr = data_access(unit, *found, value.arguments, scope, value.span);
                    return argument;
                }
            }
            if (found->binding.space || found->binding.constant || !found->members.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "imported name is not a type", value.span);
            value.name = found->binding.symbol;
        }
        if (value.value_expr) value.value_expr = expression(unit, *value.value_expr, scope);
        for (auto& argument : value.arguments) argument = type(unit, std::move(argument), scope);
        return value;
    }
    Scope generics(const Unit& unit, std::vector<AstGenericParameter>& parameters, Scope scope) {
        for (const auto& parameter : parameters) { scope.parameters.insert(parameter.name); scope.locals.insert(parameter.name); }
        for (auto& parameter : parameters) if (parameter.bound) parameter.bound = type(unit, *parameter.bound, scope);
        return scope;
    }
    std::optional<std::string> expression_path(const Ast& ast, AstExprId id) {
        const auto& value = ast.expr(id).kind;
        if (const auto* name = std::get_if<AstNameExpr>(&value)) return name->name;
        if (const auto* member = std::get_if<AstMemberExpr>(&value)) if (const auto base = expression_path(ast, member->object)) return *base + "." + member->name;
        return {};
    }
    AstExprId expression(const Unit& unit, AstExprId id, const Scope& scope, bool direct = false) {
        auto result = unit.ast.expr(id);
        if (auto* lambda = std::get_if<AstLambdaExpr>(&result.kind)) {
            if (!direct)
                throw DiagnosticError(DiagnosticKind::Semantic, "lambda requires a direct call or an auto local binding", result.span);
            if (!scope.parameters.empty() || scope.outer)
                throw DiagnosticError(DiagnosticKind::Semantic, "nested lambdas and lambdas in generic declarations are not supported", result.span);
            Scope inner;
            std::map<std::string, Span> captures;
            inner.outer = &scope;
            inner.captures = &captures;
            for (const auto& parameter : lambda->parameters) {
                if (inner.locals.contains(parameter.name))
                    throw DiagnosticError(DiagnosticKind::Semantic, "duplicate lambda parameter: " + parameter.name, parameter.span);
                local(unit, inner, parameter.name, parameter.span);
            }
            lambda->body = expression(unit, lambda->body, inner);
            std::vector<AstLambdaParameter> parameters;
            for (const auto& [name, span] : captures) parameters.push_back({name, span, true});
            parameters.insert(parameters.end(), lambda->parameters.begin(), lambda->parameters.end());
            lambda->parameters = std::move(parameters);
            return output.add_expr(std::move(result));
        }
        if (const auto* name = std::get_if<AstNameExpr>(&result.kind)) {
            if (const auto it = scope.lambdas.find(name->name); it != scope.lambdas.end()) {
                if (!direct) throw DiagnosticError(DiagnosticKind::Semantic, "lambda binding can only be called directly", result.span);
                // Resolve each specialization using the definition's lexical
                // bindings. Later locals at the call site cannot become captures.
                Scope definition;
                definition.locals = it->second.captures;
                return expression(unit, it->second.initializer, definition, true);
            }
        }
        const auto path = expression_path(unit.ast, id);
        if (path && scope.outer) {
            // A local can shadow an imported namespace. Check the root before
            // module resolution folds qualified paths into a single symbol.
            const auto root = path->substr(0, path->find('.'));
            if (scope.outer->locals.contains(root) && !scope.locals.contains(root)) {
                if (scope.outer->lambdas.contains(root))
                    throw DiagnosticError(DiagnosticKind::Semantic, "lambda cannot capture another lambda", result.span);
                scope.captures->try_emplace(root, result.span);
                if (auto* member = std::get_if<AstMemberExpr>(&result.kind))
                    member->object = expression(unit, member->object, scope);
                return output.add_expr(std::move(result));
            }
        }
        if (path) if (const auto found = resolve(unit, *path, scope.locals, result.span)) {
            if (found->binding.space) throw DiagnosticError(DiagnosticKind::Semantic, "module namespace cannot be used as a value", result.span);
            return reference(*found, result.span);
        }
        if (const auto* applied = std::get_if<AstTypeApplyExpr>(&result.kind)) {
            if (const auto base = expression_path(unit.ast, applied->object)) {
                const auto found = resolve(unit, *base, scope.locals, result.span);
                if (found && found->binding.comptime)
                    return data_access(unit, *found, applied->arguments, scope, result.span);
            }
        }
        auto child = [&](AstExprId& value) { value = expression(unit, value, scope); };
        std::visit([&](auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (requires { value.operand; }) child(value.operand);
            else if constexpr (std::is_same_v<T, AstBinaryExpr>) { child(value.lhs); child(value.rhs); }
            else if constexpr (std::is_same_v<T, AstCallExpr>) {
                const bool immediate = std::holds_alternative<AstLambdaExpr>(unit.ast.expr(value.callee).kind);
                value.callee = expression(unit, value.callee, scope, true);
                for (auto& argument : value.arguments) child(argument);
                const auto& callee = output.expr(value.callee);
                if (const auto* lambda = std::get_if<AstLambdaExpr>(&callee.kind)) {
                    // Capture before evaluating explicit arguments. An immediate
                    // call takes its snapshot here, a named one reads the saved value.
                    // Adding a read can reallocate the expression arena.
                    const auto origin = callee.span;
                    const auto parameters = lambda->parameters;
                    std::vector<AstExprId> arguments;
                    for (const auto& parameter : parameters) {
                        if (!parameter.capture) break;
                        const auto name = immediate ? parameter.name : snapshot(origin, parameter.name);
                        arguments.push_back(output.add_expr({AstNameExpr{name}, parameter.span}));
                    }
                    value.arguments.insert(value.arguments.begin(), arguments.begin(), arguments.end());
                    value.argument_names.insert(value.argument_names.begin(), arguments.size(), std::string{});
                }
            }
            else if constexpr (std::is_same_v<T, AstTypeApplyExpr>) { child(value.object); for (auto& argument : value.arguments) argument = type(unit, argument, scope); }
            else if constexpr (std::is_same_v<T, AstMemberExpr>) child(value.object);
            else if constexpr (std::is_same_v<T, AstIndexExpr>) { child(value.object); child(value.index); }
            else if constexpr (std::is_same_v<T, AstSliceExpr>) { child(value.object); for (auto* part : {&value.start, &value.stop, &value.step}) if (*part) child(**part); }
            else if constexpr (std::is_same_v<T, AstArrayExpr>) { for (auto& element : value.elements) child(element); }
        }, result.kind);
        return output.add_expr(std::move(result));
    }
    std::vector<AstAttribute> attributes(const Unit& unit, std::vector<AstAttribute> values, const Scope& scope) {
        for (auto& value : values) for (auto& argument : value.arguments) argument = expression(unit, argument, scope);
        return values;
    }
    std::vector<AstStmtId> body(const Unit& unit, const std::vector<AstStmtId>& source, Scope scope) {
        std::vector<AstStmtId> result;
        for (const auto id : source) {
            auto statement = unit.ast.stmt(id);
            if (const auto* var = std::get_if<AstVariableStmt>(&statement.kind);
                var && !var->comptime && std::holds_alternative<AstLambdaExpr>(unit.ast.expr(var->initializer).kind)) {
                if (var->type.name != "auto" || var->type.pointers || !var->type.arguments.empty())
                    throw DiagnosticError(DiagnosticKind::Semantic, "a lambda binding requires auto", var->type.span);
                if (scope.locals.contains(var->name))
                    throw DiagnosticError(DiagnosticKind::Semantic, "duplicate local: " + var->name, statement.span);
                // Ordinary auto bindings preserve creation-time values and let
                // existing alias analysis and RAII cover each capture.
                const auto definition = expression(unit, var->initializer, scope, true);
                const auto origin = output.expr(definition).span;
                const auto parameters = std::get<AstLambdaExpr>(output.expr(definition).kind).parameters;
                LambdaBinding binding{var->initializer, {}};
                for (const auto& parameter : parameters) {
                    if (!parameter.capture) break;
                    binding.captures.insert(parameter.name);
                    const auto read = output.add_expr({AstNameExpr{parameter.name}, parameter.span});
                    AstVariableStmt saved{snapshot(origin, parameter.name), {"auto", parameter.span}, read, true};
                    result.push_back(output.add_stmt({std::move(saved), parameter.span}));
                }
                local(unit, scope, var->name, statement.span);
                scope.lambdas.emplace(var->name, std::move(binding));
                continue;
            }
            if (const auto* assign = std::get_if<AstAssignStmt>(&statement.kind); assign && scope.lambdas.contains(assign->name))
                throw DiagnosticError(DiagnosticKind::Semantic, "cannot rebind a lambda: " + assign->name, statement.span);
            auto expr = [&](AstExprId& value) { value = expression(unit, value, scope); };
            std::visit([&](auto& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, AstVariableStmt>) { value.type = type(unit, value.type, scope); expr(value.initializer); local(unit, scope, value.name, statement.span); }
                else if constexpr (std::is_same_v<T, AstAssignStmt> || std::is_same_v<T, AstExprStmt>) expr(value.value);
                else if constexpr (std::is_same_v<T, AstFieldAssignStmt>) { expr(value.target); expr(value.value); }
                else if constexpr (std::is_same_v<T, AstPointerAssignStmt>) { expr(value.pointer); expr(value.value); }
                else if constexpr (std::is_same_v<T, AstReturnStmt>) { if (value.value) expr(*value.value); }
                else if constexpr (std::is_same_v<T, AstIfStmt>) { expr(value.condition); value.yes = body(unit, value.yes, scope); value.no = body(unit, value.no, scope); }
                else if constexpr (std::is_same_v<T, AstWhileStmt>) { expr(value.condition); value.body = body(unit, value.body, scope); value.otherwise = body(unit, value.otherwise, scope); }
                else if constexpr (std::is_same_v<T, AstForStmt>) {
                    expr(value.iterable); auto loop = scope; local(unit, loop, value.name, statement.span);
                    value.body = body(unit, value.body, loop); value.otherwise = body(unit, value.otherwise, scope);
                } else if constexpr (std::is_same_v<T, AstWithStmt>) {
                    expr(value.context); auto inner = scope; local(unit, inner, value.name, statement.span);
                    value.body = body(unit, value.body, inner);
                } else if constexpr (std::is_same_v<T, AstUnsafeStmt> || std::is_same_v<T, AstComptimeStmt>)
                    value.body = body(unit, value.body, scope);
                else if constexpr (std::is_same_v<T, AstMatchStmt>) {
                    expr(value.value);
                    for (auto& arm : value.arms) {
                        if (!arm.pattern.owner.empty()) if (const auto found = resolve(unit, arm.pattern.owner, scope.parameters, arm.pattern.span)) {
                            if (found->binding.space || !found->members.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "match pattern requires an enum type", arm.pattern.span);
                            arm.pattern.owner = found->binding.symbol;
                        }
                        auto pattern = scope;
                        if (arm.pattern.kind == AstPattern::Kind::Binding) local(unit, pattern, arm.pattern.name, arm.pattern.span);
                        for (const auto& name : arm.pattern.fields) local(unit, pattern, name, arm.pattern.span);
                        arm.body = body(unit, arm.body, pattern);
                    }
                }
            }, statement.kind);
            result.push_back(output.add_stmt(std::move(statement)));
        }
        return result;
    }
    AstFunction function(const Unit& unit, AstFunction value, Scope scope) {
        scope = generics(unit, value.generics, std::move(scope));
        value.return_type = type(unit, value.return_type, scope);
        for (auto& parameter : value.parameters) { parameter.type = type(unit, parameter.type, scope); local(unit, scope, parameter.name, parameter.span); }
        value.attributes = attributes(unit, std::move(value.attributes), scope);
        value.body = body(unit, value.body, scope);
        return value;
    }
    void append_comptime(const Unit& unit) {
        for (const auto id : unit.ast.comptime) {
            // Global names must remain qualified even in subsequent initializers.
            const auto statement = body(unit, {id}, {}).front();
            if (auto* variable = std::get_if<AstVariableStmt>(&output.edit_stmt(statement).kind))
                variable->name = qualified(unit, variable->name);
            output.comptime.push_back(statement);
        }
    }
    void append(const Unit& unit) {
        output.has_comptime |= unit.ast.has_comptime;
        const auto struct_base = output.structures().size(), function_base = output.functions().size();
        for (auto value : unit.ast.functions()) {
            Scope scope;
            if (value.owner) {
                const auto& owner = unit.ast.structure(*value.owner);
                for (const auto& parameter : owner.generics) { scope.parameters.insert(parameter.name); scope.locals.insert(parameter.name); }
                value.owner->value += struct_base;
            } else value.name = qualified(unit, value.name);
            (void)output.add_function(function(unit, std::move(value), scope));
        }
        for (auto value : unit.ast.structures()) {
            value.name = qualified(unit, value.name);
            const auto scope = generics(unit, value.generics, {});
            for (auto& field : value.fields) field.type = type(unit, field.type, scope);
            value.attributes = attributes(unit, std::move(value.attributes), scope);
            for (auto& method : value.methods) method.value += function_base;
            output.add_struct(std::move(value));
        }
        for (auto value : unit.ast.enums()) {
            value.name = qualified(unit, value.name);
            const auto scope = generics(unit, value.generics, {});
            for (auto& variant : value.variants) for (auto& field : variant.fields) field.type = type(unit, field.type, scope);
            output.add_enum(std::move(value));
        }
        for (auto value : unit.ast.protocols()) {
            value.name = qualified(unit, value.name);
            const auto scope = generics(unit, value.generics, {});
            value.attributes = attributes(unit, std::move(value.attributes), scope);
            for (auto& requirement : value.requirements) requirement = function(unit, std::move(requirement), scope);
            output.add_proto(std::move(value));
        }
        for (auto value : unit.ast.foreign_types) {
            value.name = qualified(unit, value.name);
            if (!value.type.empty()) {
                auto name = value.type; unsigned pointers = 0;
                while (!name.empty() && name.back() == '*') { name.pop_back(); ++pointers; }
                value.type = type(unit, {name, value.span, {}, pointers}, {}).name + std::string(pointers, '*');
            }
            output.foreign_types.push_back(std::move(value));
        }
        for (auto value : unit.ast.foreign_unsupported) { value.name = qualified(unit, value.name); output.foreign_unsupported.push_back(std::move(value)); }
        for (auto value : unit.ast.imports) { value.alias = qualified(unit, value.alias); output.imports.push_back(std::move(value)); }
        for (const auto& value : unit.ast.module_imports) output.module_imports.push_back(value);
    }
};
}

Ast resolve_modules(std::string_view source, const ForeignResolver& foreign, const ModuleOptions& options, SourceMap& sources) {
    Composer composer{foreign, options, sources, {}, {}, {}, {}};
    composer.load({options.source_path.empty() ? "<memory>" : options.source_path, std::string(source)}, {});
    const auto& entry = composer.units.front()->ast;
    if (composer.units.size() == 1 && entry.module_imports.empty() && entry.comptime.empty() &&
        std::none_of(entry.expressions().begin(), entry.expressions().end(),
                     [](const auto& expr) { return std::holds_alternative<AstLambdaExpr>(expr.kind); }))
        return std::move(composer.units.front()->ast);
    // Keep entry declarations first so its main/test names and legacy IDs retain
    // their role. All units are parsed before generic/semantic resolution.
    for (const auto& unit : composer.units) composer.append(*unit);
    // Evaluate imported constants before any module that depends on them.
    for (const auto id : composer.initialization_order) composer.append_comptime(*composer.units[id]);
    return std::move(composer.output);
}
}
