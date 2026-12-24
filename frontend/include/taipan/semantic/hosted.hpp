#pragma once

#include "taipan/semantic/symbols.hpp"
#include "taipan/semantic/types.hpp"
#include <span>

namespace taipan {

// Each operation has a fixed runtime signature. The frontend accepts the
// source overloads and TIR normalizes the arguments before verification.
enum class HostedInput { None, Text, Integer, Number };
enum class HostedResult { Void, Bool, I64, F64, Text, ResultNone, ResultText, ResultSize, ResultBuffer };
enum class HostedCall { Plain, Allocate, Offset };

struct HostedFunction {
    BuiltinId builtin;
    std::string_view symbol;
    unsigned arity;
    HostedInput input;
    HostedResult result;
    HostedCall call{HostedCall::Plain};

    constexpr auto module() const { return symbol.substr(0, symbol.find("::")); }
    constexpr auto name() const { return symbol.substr(symbol.find("::") + 2); }
    constexpr bool accepts(std::size_t count) const {
        if (builtin == BuiltinId::PathJoin) return count >= 2;
        if (builtin == BuiltinId::RandomRandrange) return count >= 1 && count <= 3;
        return count == arity;
    }
    constexpr bool checked_result() const {
        return result == HostedResult::ResultBuffer || result == HostedResult::ResultText || result == HostedResult::ResultSize || result == HostedResult::ResultNone;
    }
    TypeId input_type(const TypeStore& types, std::size_t index) const;
    // For a checked result this is the Ok payload type, not the enclosing enum.
    TypeId value_type(const TypeStore& types) const;
};

std::span<const HostedFunction> hosted_module(std::string_view module);
const HostedFunction* hosted_function(BuiltinId id);

} // namespace taipan
