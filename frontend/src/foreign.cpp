#include "taipan/foreign.hpp"
#include "taipan/support/diagnostic.hpp"
#include <set>
#include <map>

namespace taipan {
namespace {
AstNamedType imported_type(std::string name, const AstImport& source) {
    unsigned pointers = 0;
    while (!name.empty() && name.back() == '*') { name.pop_back(); ++pointers; }
    if (name != "i8" && name != "u8" && name != "i16" && name != "u16" && name != "u64" && name != "i32" && name != "i64" && name != "u32" && name != "bool"
        && name != "isize" && name != "usize" && name != "f32" && name != "f64" && name != "None") name = source.alias + "." + name;
    return {std::move(name), source.span, {}, pointers};
}
}
void resolve_imports(Ast& ast, const ForeignResolver& resolver) {
    std::set<std::string> aliases;
    std::map<std::string, std::string> constants;
    for (const auto& source : ast.imports) {
        if (!aliases.insert(source.alias).second)
            throw DiagnosticError(DiagnosticKind::Semantic, "duplicate import alias: " + source.alias, source.span);
        if (!resolver) throw DiagnosticError(DiagnosticKind::Semantic, "foreign import requires a host-provided importer", source.span);
        const auto module = resolver(source);
        for (const auto& constant : module.constants) {
            constants.emplace(source.alias + "." + constant.name, constant.text);
            ast.foreign_constants.push_back({source.alias + "." + constant.name, constant.text, source.span});
        }
        for (const auto& type : module.types) {
            auto target = type.type.empty() ? std::string{} : imported_type(type.type, source).name;
            if (!type.type.empty()) target += std::string(imported_type(type.type, source).pointers, '*');
            ast.foreign_types.push_back({source.alias + "." + type.name, std::move(target), source.span, type.identity});
        }
        for (const auto& declaration : module.functions) {
            AstFunction function{source.alias + "." + declaration.name, {}, imported_type(declaration.result, source),
                                 {}, source.span, {}};
            AstForeignFunction foreign{declaration.symbol, true, {}};
            foreign.contracts = declaration.contracts;
            for (std::size_t i = 0; i < declaration.parameters.size(); ++i) {
                const auto& parameter = declaration.parameters[i];
                function.parameters.push_back({"arg" + std::to_string(i), imported_type(parameter.type, source), source.span});
                foreign.c_strings.push_back(parameter.c_string);
            }
            function.foreign = std::move(foreign);
            (void)ast.add_function(std::move(function));
        }
        for (const auto& declaration : module.unsupported)
            ast.foreign_unsupported.push_back({source.alias + "." + declaration.name, declaration.reason, source.span});
    }
    // Resolve namespaces before generic instantiation. Import aliases are reserved in local scopes.
    std::vector<std::string> qualified(ast.expressions().size());
    for (std::size_t i = 0; i < ast.expressions().size(); ++i) {
        const auto& expression = ast.expressions()[i];
        if (const auto* name = std::get_if<AstNameExpr>(&expression.kind); name && aliases.contains(name->name)) qualified[i] = name->name;
        else if (const auto* member = std::get_if<AstMemberExpr>(&expression.kind); member && !qualified[member->object.value].empty())
            qualified[i] = qualified[member->object.value] + "." + member->name;
    }
    for (std::size_t i = 0; i < qualified.size(); ++i)
        if (qualified[i].find('.') != std::string::npos) {
            auto& expression = ast.edit_expr(AstExprId{static_cast<std::uint32_t>(i)});
            if (const auto found = constants.find(qualified[i]); found != constants.end()) expression.kind = AstIntegerExpr{found->second};
            else expression.kind = AstNameExpr{qualified[i]};
        }
}
}
