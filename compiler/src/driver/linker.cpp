#include "driver/linker.hpp"

#include <llvm/Support/raw_ostream.h>

LLD_HAS_DRIVER(elf)

lld::Result link_elf(llvm::ArrayRef<const char*> args) {
    const lld::DriverDef drivers[] = {
        {lld::Gnu, &lld::elf::link},
    };

    return lld::lldMain(
        args,
        llvm::outs(),
        llvm::errs(),
        drivers
    );
}
