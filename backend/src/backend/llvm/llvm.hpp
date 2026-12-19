#pragma once

#include <string>
#include <string_view>
#include "analysis/memory.hpp"

namespace taipan {

struct IncrementalCodegen {
    std::vector<std::size_t> source_modules;
    std::string status{"disabled"};
    unsigned module_hits{}, module_misses{}, function_hits{}, function_misses{}, write_errors{};
    bool freestanding{};
    unsigned parse_hits{}, parse_misses{}, semantic_hits{}, tir_hits{}, proof_hits{}, ir_hits{};
    unsigned ownership_hits{}, ownership_misses{}, managed_proof_hits{}, buffer_lifetime_hits{}, execution_hits{};
    unsigned pointer_hits{}, slice_hits{}, lock_hits{};
    std::vector<std::string> ir_keys;
};

struct CodegenOptions {
    bool thin_lto{};
    unsigned max_threads{1};
    unsigned* used_units{};
    std::string_view target_triple{}; // Empty selects the host.
    IncrementalCodegen* incremental{};
};
[[nodiscard]] std::string emit_llvm(const Tir& tir, const MemoryPlan& plan, bool object = false,
                                  std::string_view entrypoint = "main", const std::vector<std::string>& bridges = {},
                                  const CodegenOptions& options = {}, std::vector<std::string>* partitions = nullptr);

}
