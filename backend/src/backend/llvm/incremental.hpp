#pragma once

#include "backend/llvm/llvm.hpp"

namespace llvm {
class Function;
class Module;
class TargetMachine;
}

namespace taipan {
std::string emit_native_object(llvm::Module& module, llvm::TargetMachine& machine);
bool emit_incremental(llvm::Module& module, llvm::TargetMachine& machine,
                      const std::vector<llvm::Function*>& functions, llvm::Function* entry,
                      IncrementalCodegen& stats, std::vector<std::string>& objects);
}
