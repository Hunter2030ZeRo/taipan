#pragma once

#include "taipan/semantic/hosted.hpp"

namespace taipan::time {
inline constexpr HostedFunction sleep_ms{
    BuiltinId::TimeSleepMs, "std.time::sleep_ms", 1, HostedInput::Integer, HostedResult::Void, HostedCall::Offset,
};

inline constexpr HostedFunction functions[]{
    {BuiltinId::TimeTime, "std.time::time", 0, HostedInput::None, HostedResult::F64, HostedCall::Offset},
    {BuiltinId::TimeTimeNs, "std.time::time_ns", 0, HostedInput::None, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::TimeMonotonic, "std.time::monotonic", 0, HostedInput::None, HostedResult::F64, HostedCall::Offset},
    {BuiltinId::TimeMonotonicNs, "std.time::monotonic_ns", 0, HostedInput::None, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::TimePerfCounter, "std.time::perf_counter", 0, HostedInput::None, HostedResult::F64, HostedCall::Offset},
    {BuiltinId::TimePerfCounterNs, "std.time::perf_counter_ns", 0, HostedInput::None, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::TimeProcessTime, "std.time::process_time", 0, HostedInput::None, HostedResult::F64, HostedCall::Offset},
    {BuiltinId::TimeProcessTimeNs, "std.time::process_time_ns", 0, HostedInput::None, HostedResult::I64, HostedCall::Offset},
    {BuiltinId::TimeSleep, "std.time::sleep", 1, HostedInput::Number, HostedResult::Void, HostedCall::Offset},
    sleep_ms,
};
}
