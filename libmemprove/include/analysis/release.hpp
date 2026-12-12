#pragma once

#include "analysis/release_rules.hpp"
#include <functional>

namespace taipan::release {
// The same Boolean algebra is interpreted over bool (checked exhaustively
// against Lean's tables) and LLVM i1 values (using the backend's IR builder).
template<class T, class And>
constexpr T candidate(T active, T heap, const And& conjunction) {
    return conjunction(active, heap);
}

template<class T, class And, class Not>
constexpr T exclude_alias(T guard, T active, T same, const And& conjunction, const Not& negation) {
    return conjunction(guard, negation(conjunction(active, same)));
}

static_assert([] {
    for (bool active : {false, true})
        for (bool heap : {false, true})
            if (candidate(active, heap, std::logical_and<bool>{}) != release_rules::candidates[active][heap]) return false;
    for (bool guard : {false, true})
        for (bool active : {false, true})
            for (bool same : {false, true})
                if (exclude_alias(guard, active, same, std::logical_and<bool>{}, std::logical_not<bool>{})
                    != release_rules::retains[2 * unsigned(guard) + unsigned(active)][same]) return false;
    return true;
}(), "native release guard differs from the formal rules");
}
