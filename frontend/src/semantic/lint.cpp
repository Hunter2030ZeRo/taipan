#include "taipan/tools.hpp"
#include "taipan/frontend.hpp"
#include <algorithm>
#include <set>
#include <tuple>

namespace taipan {
namespace {
// Keep the allowlist narrow. A call returning a value can still mutate its
// receiver, perform I/O, or evaluate an argument with observable effects.
bool value_only(const FrontendResult& frontend, AstExprId id) {
    const auto& kind = frontend.ast.expr(id).kind;
    auto pure = [&](AstExprId child) { return value_only(frontend, child); };
    if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) return pure(binary->lhs) && pure(binary->rhs);
    if (const auto* test = std::get_if<AstIsNoneExpr>(&kind)) return pure(test->operand);
    if (const auto* negate = std::get_if<AstNotExpr>(&kind)) return pure(negate->operand);
    if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
        const auto& model = frontend.semantics;
        const auto callee = model.expressions.find(call->callee);
        if (callee == model.expressions.end() || !callee->second.builtin) return false;
        const auto builtin = *callee->second.builtin;
        if (callee->second.receiver_call) {
            const auto* member = std::get_if<AstMemberExpr>(&frontend.ast.expr(call->callee).kind);
            if (!member || !pure(member->object)) return false;
            const auto receiver = model.expressions.at(member->object).type;
            if (receiver != model.types.string() && receiver != model.types.string_literal()
                && builtin != BuiltinId::BufferLength) return false;
        } else if (builtin != BuiltinId::Length && builtin != BuiltinId::BufferLength
                   && builtin != BuiltinId::VecLength) return false;
        return std::ranges::all_of(call->arguments, pure);
    }
    return std::holds_alternative<AstNameExpr>(kind) || std::holds_alternative<AstBoolExpr>(kind)
        || std::holds_alternative<AstIntegerExpr>(kind) || std::holds_alternative<AstFloatExpr>(kind)
        || std::holds_alternative<AstCharExpr>(kind) || std::holds_alternative<AstStringExpr>(kind);
}

void lint_values(const FrontendResult& frontend, std::vector<LintDiagnostic>& result) {
    const auto& ast = frontend.ast;
    const auto& model = frontend.semantics;
    for (const auto& [id, target] : model.assignments) {
        const auto& statement = ast.stmt(id);
        const auto* assign = std::get_if<AstAssignStmt>(&statement.kind);
        if (!assign || !std::holds_alternative<AstNameExpr>(ast.expr(assign->value).kind)) continue;
        const auto& value = model.expressions.at(assign->value);
        if (value.symbol == target.symbol && value.type == target.type)
            result.push_back({"TP1003", "self-assignment of '" + assign->name + "'. Remove the assignment or change the right-hand side", statement.span});
    }
    std::set<TypeId> results;
    for (const auto& info : model.enums) if (info.standard_result) results.insert(info.type);
    std::set<AstExprId> discarded;
    for (const auto& statement : ast.statements()) {
        const auto* action = std::get_if<AstExprStmt>(&statement.kind);
        if (!action) continue;
        const auto info = model.expressions.find(action->value);
        // The AST also retains statements from unspecialized generic bodies.
        if (info == model.expressions.end() || info->second.type == model.types.void_type()) continue;
        const auto& expr = ast.expr(action->value);
        if (results.contains(info->second.type)) {
            result.push_back({"TP1006", "discarded Result may hide an error. Handle it with 'match' or propagate it with 'try' in a Result-returning function", expr.span});
        } else if (value_only(frontend, action->value)) {
            discarded.insert(action->value);
            const auto message = info->second.type == model.types.string() && std::holds_alternative<AstCallExpr>(expr.kind)
                ? "discarded string result. Strings are immutable, so assign or return the new string"
                : "discarded expression value. Use the value or remove the expression";
            result.push_back({"TP1004", message, expr.span});
        }
    }
    for (const auto& [id, info] : model.expressions) {
        const auto& expr = ast.expr(id);
        const auto* binary = std::get_if<AstBinaryExpr>(&expr.kind);
        if (!binary || (binary->op != BinaryOp::Equal && binary->op != BinaryOp::NotEqual)
            || discarded.contains(id)) continue;
        auto name = binary->lhs, literal = binary->rhs;
        if (std::holds_alternative<AstBoolExpr>(ast.expr(name).kind)) std::swap(name, literal);
        const auto* binding = std::get_if<AstNameExpr>(&ast.expr(name).kind);
        const auto* flag = std::get_if<AstBoolExpr>(&ast.expr(literal).kind);
        if (!binding || !flag || ast.expr(literal).constant_type || !model.expressions.at(name).symbol) continue;
        const bool negate = (binary->op == BinaryOp::NotEqual) == flag->value;
        result.push_back({"TP1005", "redundant boolean comparison. Use '" + (negate ? "not " + binding->name : binding->name) + "'", expr.span});
    }
}
}

std::vector<LintDiagnostic> lint_source(std::string_view source, const ForeignResolver& resolver, const ModuleOptions& modules) {
    return lint_frontend(analyze_source(source, resolver, modules));
}

std::vector<LintDiagnostic> lint_frontend(const FrontendResult& frontend) {
    std::set<SymbolId> read;
    for (const auto& [id, expression] : frontend.semantics.expressions) {
        (void)id;
        if (expression.symbol) read.insert(*expression.symbol);
    }
    std::vector<LintDiagnostic> result;
    lint_values(frontend, result);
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
    std::sort(result.begin(), result.end(), [](const auto& lhs, const auto& rhs) {
        return std::tie(lhs.span.start, lhs.span.end, lhs.code, lhs.message)
             < std::tie(rhs.span.start, rhs.span.end, rhs.code, rhs.message);
    });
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
        auto& test = result.emplace_back(TestInfo{declaration.name, declaration.span});
        for (std::size_t i = 0; i < function.parameters.size(); ++i)
            test.parameters.push_back({declaration.parameters[i].name,
                std::string(frontend.semantics.types.name(function.parameters[i].type))});
    }
    return result;
}
}
