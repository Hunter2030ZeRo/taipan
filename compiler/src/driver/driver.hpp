#pragma once

#include <string>
#include <string_view>
#include <filesystem>
#include <vector>

namespace taipan {

enum class OutputKind { Check, Llvm, Object, Memory, Executable };
[[nodiscard]] std::string compile(std::string_view source, OutputKind output);

struct ElfLinkConfig {
    std::string emulation;
    std::filesystem::path dynamic_linker;

    std::vector<std::filesystem::path> startup_objs;
    std::vector<std::filesystem::path> lib_paths;

    std::vector<std::string> runtime_args;
    std::vector<std::filesystem::path> termination_objs;
};

[[nodiscard]] ElfLinkConfig native_elf_link_config();

struct LinkResult {
    int retCode;
    bool canRunAgain;
};

[[nodiscard]] LinkResult build_executable(
    std::string_view source, 
    const std::filesystem::path& output, 
    const ElfLinkConfig& config
);

}
