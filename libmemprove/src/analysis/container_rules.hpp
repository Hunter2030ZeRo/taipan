// Generated from proof/Containers.lean; do not edit by hand.
#pragma once

namespace taipan::container_rules {
inline constexpr bool transfer[2][2][2] = {{{1, 0}, {0, 0}}, {{0, 0}, {0, 0}}};
inline constexpr bool access[2][2][2] = {{{1, 1}, {1, 0}}, {{0, 0}, {0, 0}}};
inline constexpr bool returns_view[2][2][2] = {{{0, 0}, {0, 0}}, {{0, 1}, {1, 1}}};
inline constexpr bool track_view[2][2] = {{0, 1}, {1, 1}};
inline constexpr bool exclusive_lock[2][2] = {{0, 1}, {1, 1}};
inline constexpr bool guard_exit[2][2] = {{1, 1}, {1, 0}};
inline constexpr bool edit[2][2] = {{1, 1}, {1, 0}};
inline constexpr bool escapes[2][2] = {{0, 0}, {0, 1}};
inline constexpr bool selected[2][2] = {{1, 1}, {0, 1}};
}
