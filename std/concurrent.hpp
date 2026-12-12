#pragma once

#include "module.hpp"

// Stage 0 embeds this module's declarations in the frontend. The source
// resolver cannot shadow them, and no OS support is linked by an import.
namespace taipan::concurrent {
inline constexpr std::string_view module = "std.concurrent";

inline constexpr ModuleExport task{"Task", "std.concurrent::Task"};
inline constexpr ModuleExport executor{"Executor", "std.concurrent::Executor"};
inline constexpr ModuleExport exports[]{
    task, executor,
    {"yield_now", "std.concurrent::yield_now"},
    {"wait_readable", "std.concurrent::wait_readable"},
    {"wait_writable", "std.concurrent::wait_writable"},
    {"read_byte", "std.concurrent::read_byte"},
    {"write_byte", "std.concurrent::write_byte"},
};

constexpr bool is_constructor(std::string_view symbol) {
    return symbol == task.symbol || symbol == executor.symbol;
}
}
