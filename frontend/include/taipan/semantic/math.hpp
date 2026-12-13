#pragma once

#include "taipan/semantic/symbols.hpp"
#include "taipan/semantic/types.hpp"

namespace taipan {

enum class MathResult { Float, Integer, Boolean };

struct MathFunction {
    BuiltinId builtin;
    const char* symbol;
    unsigned arity;
    MathResult result{MathResult::Float};

    constexpr const char* name() const { return symbol + std::string_view("std.math::").size(); }
    constexpr bool accepts(std::size_t n) const {
        return n == arity || (builtin == BuiltinId::MathLog && n == 2);
    }
    TypeId return_type(const TypeStore& types) const {
        if (result == MathResult::Integer) return types.i64();
        if (result == MathResult::Boolean) return types.boolean();
        return types.f64();
    }
};

// The module resolver, semantic checker, TIR validator and backend share
// this signature table. Names become visible only through std.math imports.
inline constexpr MathFunction math_functions[]{
    {BuiltinId::MathSqrt, "std.math::sqrt", 1},
    {BuiltinId::MathCbrt, "std.math::cbrt", 1},
    {BuiltinId::MathExp, "std.math::exp", 1},
    {BuiltinId::MathExpm1, "std.math::expm1", 1},
    {BuiltinId::MathLog, "std.math::log", 1},
    {BuiltinId::MathLog2, "std.math::log2", 1},
    {BuiltinId::MathLog10, "std.math::log10", 1},
    {BuiltinId::MathLog1p, "std.math::log1p", 1},
    {BuiltinId::MathPow, "std.math::pow", 2},
    {BuiltinId::MathFabs, "std.math::fabs", 1},
    {BuiltinId::MathHypot, "std.math::hypot", 2},
    {BuiltinId::MathCopysign, "std.math::copysign", 2},
    {BuiltinId::MathFmod, "std.math::fmod", 2},
    {BuiltinId::MathRemainder, "std.math::remainder", 2},
    {BuiltinId::MathSin, "std.math::sin", 1},
    {BuiltinId::MathCos, "std.math::cos", 1},
    {BuiltinId::MathTan, "std.math::tan", 1},
    {BuiltinId::MathAsin, "std.math::asin", 1},
    {BuiltinId::MathAcos, "std.math::acos", 1},
    {BuiltinId::MathAtan, "std.math::atan", 1},
    {BuiltinId::MathAtan2, "std.math::atan2", 2},
    {BuiltinId::MathDegrees, "std.math::degrees", 1},
    {BuiltinId::MathRadians, "std.math::radians", 1},
    {BuiltinId::MathFloor, "std.math::floor", 1, MathResult::Integer},
    {BuiltinId::MathCeil, "std.math::ceil", 1, MathResult::Integer},
    {BuiltinId::MathTrunc, "std.math::trunc", 1, MathResult::Integer},
    {BuiltinId::MathIsfinite, "std.math::isfinite", 1, MathResult::Boolean},
    {BuiltinId::MathIsinf, "std.math::isinf", 1, MathResult::Boolean},
    {BuiltinId::MathIsnan, "std.math::isnan", 1, MathResult::Boolean},
    {BuiltinId::MathExp2, "std.math::exp2", 1},
    {BuiltinId::MathSinh, "std.math::sinh", 1},
    {BuiltinId::MathCosh, "std.math::cosh", 1},
    {BuiltinId::MathTanh, "std.math::tanh", 1},
    {BuiltinId::MathAsinh, "std.math::asinh", 1},
    {BuiltinId::MathAcosh, "std.math::acosh", 1},
    {BuiltinId::MathAtanh, "std.math::atanh", 1},
    {BuiltinId::MathErf, "std.math::erf", 1},
    {BuiltinId::MathErfc, "std.math::erfc", 1},
    {BuiltinId::MathNextafter, "std.math::nextafter", 2},
    {BuiltinId::MathIsclose, "std.math::isclose", 4, MathResult::Boolean},
};

inline constexpr const MathFunction* math_function(BuiltinId id) {
    if (id < BuiltinId::MathSqrt) return nullptr;
    for (const auto& function : math_functions)
        if (function.builtin == id) return &function;
    return nullptr;
}

}
