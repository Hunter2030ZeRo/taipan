#pragma once

#include "taipan/semantic/hosted.hpp"

namespace taipan::path {
inline constexpr HostedFunction functions[]{
    {BuiltinId::PathJoin, "std.path::join", 2, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathBaseName, "std.path::base_name", 1, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathDirName, "std.path::dir_name", 1, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathStem, "std.path::stem", 1, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathExtension, "std.path::extension", 1, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathNormalize, "std.path::normalize", 1, HostedInput::Text, HostedResult::Text, HostedCall::Allocate},
    {BuiltinId::PathIsAbsolute, "std.path::is_absolute", 1, HostedInput::Text, HostedResult::Bool},
};
}
