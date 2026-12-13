#pragma once

#include "taipan/semantic/hosted.hpp"

namespace taipan::io {
inline constexpr HostedFunction functions[]{
    {BuiltinId::IoReadLine, "std.io::read_line", 0, HostedInput::None, HostedResult::ResultText, HostedCall::Allocate},
    {BuiltinId::IoReadAll, "std.io::read_all", 0, HostedInput::None, HostedResult::ResultText, HostedCall::Allocate},
    {BuiltinId::IoWrite, "std.io::write", 1, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::IoWriteLine, "std.io::write_line", 1, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::IoWriteError, "std.io::write_error", 1, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::IoFlush, "std.io::flush", 0, HostedInput::None, HostedResult::ResultNone, HostedCall::Allocate},
};
}
