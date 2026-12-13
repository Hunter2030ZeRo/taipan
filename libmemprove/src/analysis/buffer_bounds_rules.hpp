// Generated from proof/BufferBounds.lean; do not edit by hand.
#pragma once

namespace taipan::buffer_bounds_rules {
// [nonnegative index][below length][write][byte fits]
inline constexpr bool direct[2][2][2][2] = {
    {{{0, 0}, {0, 0}}, {{0, 0}, {0, 0}}},
    {{{0, 0}, {0, 0}}, {{1, 1}, {0, 1}}},
};
}
