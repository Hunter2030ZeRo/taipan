#pragma once

#include <string_view>

// Stage 0 embeds this module's declarations in the frontend. The source
// resolver cannot shadow them, and no OS support is linked by an import.
namespace taipan::concurrent {
inline constexpr std::string_view module = "std.concurrent";

struct Export {
    const char* name;
    const char* symbol;
};

// A resolved symbol cannot be spelled by a source identifier or member path.
inline constexpr Export task{"Task", "std.concurrent::Task"};
inline constexpr Export executor{"Executor", "std.concurrent::Executor"};
inline constexpr Export exports[]{
    task, executor,
    {"yield_now", "std.concurrent::yield_now"},
    {"sleep_ms", "std.concurrent::sleep_ms"},
    {"wait_readable", "std.concurrent::wait_readable"},
    {"wait_writable", "std.concurrent::wait_writable"},
    {"read_byte", "std.concurrent::read_byte"},
    {"write_byte", "std.concurrent::write_byte"},
};

constexpr bool is_constructor(std::string_view symbol) {
    return symbol == task.symbol || symbol == executor.symbol;
}
}
