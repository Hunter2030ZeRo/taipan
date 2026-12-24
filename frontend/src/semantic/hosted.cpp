#include "taipan/semantic/hosted.hpp"
#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/integer.h"
#include "io.hpp"
#include "fs.hpp"
#include "path.hpp"
#include "random.hpp"
#include "time.hpp"
#include <bit>
#include <cmath>

namespace taipan {
namespace {
constexpr std::span<const HostedFunction> modules[]{
    io::functions,
    fs::functions,
    path::functions,
    random::functions,
    time::functions,
};
}

std::span<const HostedFunction> hosted_module(std::string_view module) {
    for (auto functions : modules) if (functions.front().module() == module) return functions;
    return {};
}

const HostedFunction* hosted_function(BuiltinId id) {
    if (id < BuiltinId::IoReadLine) return nullptr;
    for (auto functions : modules)
        for (const auto& f : functions) if (f.builtin == id) return &f;
    return nullptr;
}

std::optional<BuiltinId> find_hosted_builtin(std::string_view symbol) {
    for (const auto& f : hosted_module(symbol.substr(0, symbol.find("::"))))
        if (f.symbol == symbol) return f.builtin;
    return {};
}

TypeId HostedFunction::input_type(const TypeStore& types, std::size_t index) const {
    if (index == 1 && (builtin == BuiltinId::FsWriteBytes || builtin == BuiltinId::FsAppendBytes)) return types.buffer();
    switch (input) {
    case HostedInput::Text: return types.string();
    case HostedInput::Integer: return types.i64();
    case HostedInput::Number: return types.f64();
    case HostedInput::None: return types.void_type();
    }
    throw DiagnosticError(DiagnosticKind::Internal, "invalid standard function input", {});
}

TypeId HostedFunction::value_type(const TypeStore& types) const {
    switch (result) {
    case HostedResult::ResultBuffer: return types.buffer();
    case HostedResult::Void: return types.void_type();
    case HostedResult::Bool: return types.boolean();
    case HostedResult::I64: case HostedResult::ResultSize: return types.i64();
    case HostedResult::F64: return types.f64();
    case HostedResult::Text: case HostedResult::ResultText: return types.string();
    case HostedResult::ResultNone: return types.none();
    }
    throw DiagnosticError(DiagnosticKind::Internal, "invalid standard function result", {});
}

TypeId Semantic::hosted_type(const HostedFunction& fn, Span span) {
    if (!fn.checked_result()) return fn.value_type(model_.types);
    const auto payload = fn.result == HostedResult::ResultBuffer ? "Buffer" :
                         fn.result == HostedResult::ResultText ? "str" :
                         fn.result == HostedResult::ResultSize ? "i64" : "None";
    const auto type = resolve_type({"Result", span, {{payload, span}, {"i32", span}}});
    if (!is_result(type))
        throw DiagnosticError(DiagnosticKind::Semantic, "standard I/O requires the prelude Result type", span);
    return type;
}

std::vector<TypeId> Semantic::hosted_arguments(const HostedFunction& fn, const AstCallExpr& call, Span span) {
    auto fail = [&](const std::string& message) {
        throw DiagnosticError(DiagnosticKind::Semantic, std::string(fn.module()) + "." + std::string(fn.name()) + ": " + message, span);
    };
    if (!fn.accepts(call.arguments.size())) fail("incorrect argument count for " + std::string(fn.name()));
    check_runtime_symbols(span);
    std::vector<TypeId> parameters;
    for (const auto arg : call.arguments) {
        if (fn.builtin == BuiltinId::TimeSleepMs) {
            expression(arg, model_.types.i64());
            parameters.push_back(model_.types.i64());
        } else if (fn.input_type(model_.types, parameters.size()) == model_.types.buffer()) {
            expression(arg, model_.types.buffer());
            parameters.push_back(model_.types.buffer());
        } else if (fn.input == HostedInput::Text) {
            const auto known = known_type(arg).value_or(literal_context(arg));
            if (known != model_.types.string() && known != model_.types.string_literal()) fail("expected str");
            expression(arg, model_.types.string());
            parameters.push_back(model_.types.string());
        } else {
            const auto source = known_type(arg).value_or(literal_context(arg));
            if (fn.input == HostedInput::Integer && !model_.types.is_integer(source)) fail("expected an integer");
            if (!model_.types.is_numeric(source)) fail("expected a number");
            expression(arg, source);
            parameters.push_back(source);
        }
    }
    auto integer = [&](std::size_t index) -> std::optional<std::int64_t> {
        const auto n = constant_integer(call.arguments[index]);
        if (!n) return {};
        const auto width = model_.types.integer_width(n->type);
        const bool sign = model_.types.integer_signed(n->type);
        std::uint64_t bits{};
        if (taipan_integer_encode(taipan_integer_magnitude(n->bits, width, sign),
                taipan_integer_negative(n->bits, width, sign), 64, true, &bits)) fail("argument exceeds i64 range");
        return std::bit_cast<std::int64_t>(bits);
    };
    if (fn.builtin == BuiltinId::RandomRandrange) {
        const auto n = parameters.size();
        const auto start = n == 1 ? std::optional<std::int64_t>{0} : integer(0);
        const auto stop = integer(n == 1 ? 0 : 1);
        const auto step = n == 3 ? integer(2) : std::optional<std::int64_t>{1};
        if (step == 0) fail("step must not be zero");
        if (start && stop && step && (*step > 0 ? *start >= *stop : *start <= *stop)) fail("empty range");
    } else if (fn.builtin == BuiltinId::RandomRandint) {
        const auto first = integer(0), last = integer(1);
        if (first && last && *first > *last) fail("empty range");
    } else if (fn.builtin == BuiltinId::RandomSeed) {
        (void)integer(0);
    } else if (fn.builtin == BuiltinId::TimeSleepMs) {
        if (const auto ms = integer(0); ms && *ms < 0) fail("sleep_ms duration must not be negative");
    } else if (fn.builtin == BuiltinId::TimeSleep) {
        const auto seconds = constant_float(call.arguments.front());
        const auto whole = integer(0);
        if ((seconds && (!std::isfinite(*seconds) || *seconds < 0)) || (whole && *whole < 0))
            fail("duration must be finite and nonnegative");
    }
    return parameters;
}

} // namespace taipan
