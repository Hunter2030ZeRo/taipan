#pragma once

#include "taipan/semantic/hosted.hpp"

namespace taipan::random {
inline constexpr HostedFunction functions[]{
    {BuiltinId::RandomSeed, "std.random::seed", 1, HostedInput::Integer, HostedResult::Void},
    {BuiltinId::RandomRandom, "std.random::random", 0, HostedInput::None, HostedResult::F64},
    {BuiltinId::RandomRandint, "std.random::randint", 2, HostedInput::Integer, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::RandomRandrange, "std.random::randrange", 3, HostedInput::Integer, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::RandomUniform, "std.random::uniform", 2, HostedInput::Number, HostedResult::F64},
};
}
