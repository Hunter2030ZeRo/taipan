#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"
#include "concurrent.hpp"

#include <algorithm>

namespace taipan {
namespace {
[[noreturn]] void fail(std::string message, Span span) {
    throw DiagnosticError(DiagnosticKind::Semantic, std::move(message), span);
}
}

void Semantic::handle_read(AstExprId id, TypeId type, std::string_view message) {
    const auto& expr = ast_.expr(id);
    const auto* name = std::get_if<AstNameExpr>(&expr.kind);
    const auto local = name ? locals_.find(name->name) : locals_.end();
    if (local == locals_.end() || local->second.type != type) fail(std::string(message), expr.span);
    model_.expressions.emplace(id, ExpressionInfo{type, local->second.id, {}});
}

TypeId Semantic::task_call_type(std::string_view name, const AstCallExpr& call) {
    if (name == concurrent::executor.symbol) return model_.types.executor();
    if (!call.arguments.empty())
        if (const auto* target = std::get_if<AstNameExpr>(&ast_.expr(call.arguments.front()).kind))
            if (!locals_.contains(target->name))
                if (const auto found = functions_.find(target->name); found != functions_.end())
                    return model_.types.task_type(found->second.return_type);
    // Keep inference on the handle path so task_expression can report the
    // malformed callable rather than an unrelated scalar type mismatch.
    return model_.types.task_type(model_.types.void_type());
}

TypeId Semantic::task_expression(AstExprId id, std::string_view name, std::optional<TypeId> expected) {
    const auto& expr = ast_.expr(id);
    const auto& call = std::get<AstCallExpr>(expr.kind);
    if (scoped_creation_ != id)
        fail(name == concurrent::executor.symbol
            ? "Executor must initialize a fresh auto local binding"
            : "Task must initialize a fresh auto local binding or be a standalone statement", expr.span);
    check_runtime_symbols(expr.span);
    auto argument_name = [&](std::size_t index) -> std::string_view {
        return call.argument_names.empty() ? std::string_view{} : call.argument_names.at(index);
    };
    auto finish = [&](TypeId type) {
        if (expected) require_type(type, *expected, expr.span);
        // These compiler-known operations deliberately carry no ordinary
        // function id: scheduling the target is not a synchronous call here.
        model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type({}, type), {}, {}});
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        return type;
    };
    if (name == concurrent::executor.symbol) {
        std::optional<AstExprId> mode_argument, workers;
        for (std::size_t i = 0; i < call.arguments.size(); ++i) {
            const auto argument = call.arguments[i];
            const auto keyword = argument_name(i);
            if (keyword == "mode") {
                if (mode_argument) fail("duplicate Executor mode", ast_.expr(argument).span);
                mode_argument = argument;
            } else if (keyword == "workers") {
                if (workers) fail("duplicate Executor workers", ast_.expr(argument).span);
                workers = argument;
            } else fail("Executor requires named mode and optional workers arguments", ast_.expr(argument).span);
        }
        if (!mode_argument) fail("Executor requires an explicit mode", expr.span);
        expression(*mode_argument, model_.types.string());
        const auto text = constant_string(*mode_argument);
        if (!text) fail("Executor mode must be a compile-time string", ast_.expr(*mode_argument).span);
        ExecutorMode mode;
        if (*text == "local") mode = ExecutorMode::Local;
        else if (*text == "pool") mode = ExecutorMode::Pool;
        else if (*text == "thread") mode = ExecutorMode::Thread;
        else fail("Executor mode must be local, pool or thread", ast_.expr(*mode_argument).span);
        if (mode == ExecutorMode::Pool) {
            if (!workers) fail("pool Executor requires an explicit workers count", expr.span);
            expression(*workers, model_.types.i64());
            if (const auto value = constant_integer(*workers))
                if (!value->bits || (value->bits >> 63))
                    fail("Executor workers must be positive", ast_.expr(*workers).span);
        } else if (workers) fail("workers is only supported for a pool Executor", ast_.expr(*workers).span);
        model_.executors.emplace(id, ExecutorInfo{mode, workers});
        return finish(model_.types.executor());
    }

    if (call.arguments.empty() || !argument_name(0).empty())
        fail("Task requires a named function followed by positional arguments and executor=", expr.span);
    const auto target_id = call.arguments.front();
    const auto* target = std::get_if<AstNameExpr>(&ast_.expr(target_id).kind);
    if (!target || locals_.contains(target->name) || !functions_.contains(target->name))
        fail("Task target must be a direct non-generic Taipan function", ast_.expr(target_id).span);
    const auto function = functions_.at(target->name);
    const auto& declaration = ast_.function(function.id);
    if (declaration.foreign || declaration.owner || function.receiver)
        fail("Task target must be a direct Taipan function without a receiver or FFI signature", ast_.expr(target_id).span);
    for (const auto type : function.parameters)
        if (!model_.types.is_task_capture(type))
            fail("unsupported Task capture type " + std::string(model_.types.name(type))
                + "; expected a scalar, Buffer, Vec, str or a plain struct of these types", ast_.expr(target_id).span);
    if (!model_.types.is_task_result(function.return_type))
        fail("Task target must return a scalar or None", ast_.expr(target_id).span);
    for (std::size_t i = 0; i < model_.types.size(); ++i)
        if (model_.types.get(TypeId{static_cast<std::uint32_t>(i)}).releaser == function.id)
            fail("resource release function is reserved for automatic cleanup", ast_.expr(target_id).span);

    std::vector<AstExprId> arguments;
    std::optional<AstExprId> executor;
    for (std::size_t i = 1; i < call.arguments.size(); ++i) {
        const auto argument = call.arguments[i];
        const auto keyword = argument_name(i);
        if (keyword == "executor") {
            if (executor) fail("duplicate Task executor", ast_.expr(argument).span);
            executor = argument;
        } else if (!keyword.empty()) fail("Task only accepts executor= after positional function arguments", ast_.expr(argument).span);
        else {
            if (executor) fail("positional argument follows Task executor", ast_.expr(argument).span);
            arguments.push_back(argument);
        }
    }
    if (!executor) fail("Task requires an explicit executor= local binding", expr.span);
    handle_read(*executor, model_.types.executor(), "Task executor must name a live Executor local binding");
    if (arguments.size() != function.parameters.size())
        fail("incorrect argument count for Task target " + target->name, expr.span);
    model_.expressions.emplace(target_id, ExpressionInfo{function.type, {}, function.id});
    for (std::size_t i = 0; i < arguments.size(); ++i) expression(arguments[i], function.parameters[i]);
    model_.tasks.emplace(id, TaskInfo{function.id, std::move(arguments), *executor});
    return finish(model_.types.task_type(function.return_type));
}

void Semantic::task_access() {
    for (const auto& [expression, task] : model_.tasks) {
        const auto& function = model_.functions.at(task.function.value);
        if (function.mutates_receiver || std::any_of(function.parameters.begin(), function.parameters.end(), [](const auto& parameter) {
                return parameter.access == AccessMode::InOut || parameter.access == AccessMode::Sink;
            }))
            throw DiagnosticError(DiagnosticKind::Semantic, "Task target requires unsupported mutable capture access", ast_.expr(expression).span);
    }
}

}
