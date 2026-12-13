#include "taipan/tools.hpp"
#include "taipan/frontend.hpp"
#include <algorithm>
#include <set>

namespace taipan {
std::vector<LintDiagnostic> lint_source(std::string_view source, const ForeignResolver& resolver, const ModuleOptions& modules) {
    const auto frontend = analyze_source(source, resolver, modules);
    std::set<SymbolId> read;
    for (const auto& [id, expression] : frontend.semantics.expressions) {
        (void)id;
        if (expression.symbol) read.insert(*expression.symbol);
    }
    std::vector<LintDiagnostic> result;
    for (const auto& [id, arms] : frontend.semantics.matches)
        for (const auto& arm : arms) for (const auto& binding : arm.bindings)
            if (!binding.name.starts_with('_') && !read.contains(binding.variable.symbol))
                result.push_back({"TP1001", "unused local: " + binding.name, binding.span});
    for (const auto& [id, variable] : frontend.semantics.variables) {
        const auto& statement = frontend.ast.stmt(id);
        std::string name;
        if (const auto* declaration = std::get_if<AstVariableStmt>(&statement.kind)) name = declaration->name;
        else if (const auto* loop = std::get_if<AstForStmt>(&statement.kind)) name = loop->name;
        else if (const auto* guard = std::get_if<AstWithStmt>(&statement.kind)) {
            // A write-only binding still publishes its value when the guard exits.
            if (std::ranges::any_of(frontend.semantics.assignments, [&](const auto& item) {
                    return item.second.symbol == variable.symbol;
                })) continue;
            name = guard->name;
        }
        if (!name.empty() && name[0] != '_' && !read.contains(variable.symbol))
            result.push_back({"TP1001", "unused local: " + name, statement.span});
    }
    for (const auto& function : frontend.semantics.functions) {
        const auto& declaration = frontend.ast.function(function.id);
        if (declaration.foreign) continue;
        for (std::size_t i = 0; i < function.parameters.size(); ++i) {
            const auto& parameter = declaration.parameters[i];
            const bool receiver = declaration.owner && i == 0 && parameter.name == "self";
            if (!receiver && !parameter.name.starts_with('_') && !read.contains(function.parameters[i].symbol))
                result.push_back({"TP1002", "unused parameter: " + parameter.name, parameter.span});
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& lhs, const auto& rhs) { return lhs.span.start < rhs.span.start; });
    result.erase(std::unique(result.begin(), result.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.span.start == rhs.span.start && lhs.span.end == rhs.span.end && lhs.code == rhs.code && lhs.message == rhs.message;
    }), result.end());
    std::erase_if(result, [&](const auto& diagnostic) { return !frontend.sources.primary(diagnostic.span); });
    for (auto& diagnostic : result) diagnostic.location = frontend.sources.locate(diagnostic.span);
    return result;
}

std::vector<TestInfo> discover_tests(std::string_view source, const ForeignResolver& resolver, const ModuleOptions& modules) {
    const auto frontend = analyze_source(source, resolver, modules);
    std::vector<TestInfo> result;
    for (const auto& function : frontend.semantics.functions) {
        if (!function.test) continue;
        const auto& declaration = frontend.ast.function(function.id);
        if (!frontend.sources.primary(declaration.span)) continue;
        result.push_back({declaration.name, declaration.span});
    }
    return result;
}
}
