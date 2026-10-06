#pragma once

#include <cstddef>
#include <compare>

namespace taipan {

struct Span {
    std::size_t start{};
    std::size_t end{};

    [[nodiscard]]
    constexpr Span join(Span other) const noexcept {
        return {
            .start = start,
            .end = other.end,
        };
    }

    auto operator<=>(const Span&) const = default;
};

}
