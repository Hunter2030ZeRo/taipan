#pragma once

#include <string>
#include <string_view>
#include <filesystem>
#include <optional>
#include <vector>
#include "taipan/imports.hpp"

namespace taipan {

enum class OutputKind { Check, Llvm, Object, Memory, Executable, MemoryJson, Verify };
struct CompileOptions : ImportOptions {
    std::vector<std::string> library_paths, libraries, objects;
    std::vector<std::string> module_paths;
    std::string target{"native"};
    std::filesystem::path output_path;
    unsigned threads{}; // zero: automatically bounded by available hardware
    bool thin_lto{};
    bool time_report{};
    // Optional structured results, including counterexamples on proof failure.
    std::string* verification_json{};
    std::optional<bool> incremental; // unset selects adaptive executable code generation
};
[[nodiscard]] std::string compile(std::string_view source, OutputKind output,
                                  std::string_view test = {}, const CompileOptions& options = {});

struct ElfLinkConfig {
    std::string emulation;
    std::filesystem::path dynamic_linker;

    std::vector<std::filesystem::path> startup_objs;
    std::vector<std::filesystem::path> lib_paths;

    std::vector<std::string> runtime_args;
    std::vector<std::filesystem::path> termination_objs;
};

[[nodiscard]] ElfLinkConfig native_elf_link_config();
[[nodiscard]] std::vector<std::string_view> supported_targets();
[[nodiscard]] ElfLinkConfig target_elf_link_config(const CompileOptions& options);
[[nodiscard]] std::string native_build_inputs(std::string_view source = {}, const CompileOptions& options = {});

struct LinkResult {
    int retCode;
    bool canRunAgain;
};

[[nodiscard]] LinkResult build_executable(
    std::string_view source, 
    const std::filesystem::path& output, 
    const ElfLinkConfig& config,
    std::string_view test = {}, const CompileOptions& options = {}
);

}
