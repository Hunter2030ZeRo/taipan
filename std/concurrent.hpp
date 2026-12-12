#pragma once

#include <string_view>

// Stage 0 embeds this module's declarations in the frontend. The source
// resolver cannot shadow them, and no OS support is linked by an import.
namespace taipan::concurrent {
inline constexpr std::string_view module = "std.concurrent";

struct Constructor {
    const char* name;
    const char* symbol;
};

// A resolved symbol cannot be spelled by a source identifier or member path.
inline constexpr Constructor task{"Task", "std.concurrent::Task"};
inline constexpr Constructor executor{"Executor", "std.concurrent::Executor"};
inline constexpr Constructor exports[]{task, executor};

constexpr bool is_constructor(std::string_view symbol) {
    return symbol == task.symbol || symbol == executor.symbol;
}
}
