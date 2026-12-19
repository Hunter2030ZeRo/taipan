#pragma once

#include "ir/tir.hpp"
#include <set>

namespace taipan {

// Strongly connected functions share one fixed point. Dependencies are
// indices into the returned vector, always earlier than their callers.
struct OwnershipGroup {
    std::vector<std::size_t> members;
    // Dense IDs are local to the component, independent of earlier
    // unrelated declarations added to the same compilation.
    std::vector<TypeId> types;
    std::vector<AstFunctionId> references;
    std::set<std::size_t> dependencies;
    bool managed{};
};

[[nodiscard]] std::vector<OwnershipGroup> ownership_groups(const Tir& tir);

}
