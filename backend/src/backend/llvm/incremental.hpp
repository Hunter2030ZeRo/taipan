#pragma once

#include "backend/llvm/llvm.hpp"
#include <filesystem>

namespace llvm {
class Function;
class Module;
class TargetMachine;
}

namespace taipan {
namespace incremental {
std::string digest(std::string_view tag, std::string_view bytes);
std::filesystem::path cache_directory(bool freestanding);
struct Cache {
    std::filesystem::path dir;
    std::string read(const std::string& key) const;
    bool write(const std::string& key, std::string_view bytes) const;
};
bool restore_ir(llvm::Function& target, const Cache& cache, const std::string& key);
}
std::string emit_native_object(llvm::Module& module, llvm::TargetMachine& machine);
bool emit_incremental(llvm::Module& module, llvm::TargetMachine& machine,
                      const std::vector<llvm::Function*>& functions, llvm::Function* entry,
                      IncrementalCodegen& stats, std::vector<std::string>& objects);
}
