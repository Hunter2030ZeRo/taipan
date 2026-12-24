#pragma once

#include "taipan/semantic/hosted.hpp"

namespace taipan::fs {
inline constexpr HostedFunction functions[]{
    {BuiltinId::FsReadBytes, "std.fs::read_bytes", 1, HostedInput::Text, HostedResult::ResultBuffer, HostedCall::Allocate},
    {BuiltinId::FsWriteBytes, "std.fs::write_bytes", 2, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::FsAppendBytes, "std.fs::append_bytes", 2, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::FsReadText, "std.fs::read_text", 1, HostedInput::Text, HostedResult::ResultText, HostedCall::Allocate},
    {BuiltinId::FsWriteText, "std.fs::write_text", 2, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::FsAppendText, "std.fs::append_text", 2, HostedInput::Text, HostedResult::ResultNone, HostedCall::Allocate},
    {BuiltinId::FsCurrentDir, "std.fs::current_dir", 0, HostedInput::None, HostedResult::ResultText, HostedCall::Allocate},
    {BuiltinId::FsFileSize, "std.fs::file_size", 1, HostedInput::Text, HostedResult::ResultSize},
    {BuiltinId::FsMakeDir, "std.fs::make_dir", 1, HostedInput::Text, HostedResult::ResultNone},
    {BuiltinId::FsRemoveDir, "std.fs::remove_dir", 1, HostedInput::Text, HostedResult::ResultNone},
    {BuiltinId::FsRemoveFile, "std.fs::remove_file", 1, HostedInput::Text, HostedResult::ResultNone},
    {BuiltinId::FsRename, "std.fs::rename", 2, HostedInput::Text, HostedResult::ResultNone},
    {BuiltinId::FsExists, "std.fs::exists", 1, HostedInput::Text, HostedResult::Bool},
    {BuiltinId::FsIsFile, "std.fs::is_file", 1, HostedInput::Text, HostedResult::Bool},
    {BuiltinId::FsIsDir, "std.fs::is_dir", 1, HostedInput::Text, HostedResult::Bool},
};
}
