#pragma once

#include <lld/Common/Driver.h>

lld::Result link_elf(llvm::ArrayRef<const char*> args);
