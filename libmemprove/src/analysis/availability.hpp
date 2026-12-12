#pragma once

#include "initialization_rules.hpp"
#include <optional>

namespace taipan::availability {
enum class Op : unsigned { Read = 0, Write = 1, Drop = 2 };

constexpr bool implies(bool known, bool actual) {
    return initialization_rules::implications[known][actual];
}

constexpr std::optional<bool> advance(bool initialized, Op op) {
    const auto next = initialization_rules::transitions[initialized][static_cast<unsigned>(op)];
    if (next > 1) return std::nullopt;
    return next == 1;
}
}
