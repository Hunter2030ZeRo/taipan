#pragma once

#include <string_view>

namespace taipan {
// Embedded modules use a resolved symbol that cannot be spelled by a source
// identifier or member path. Importing them requires no filesystem lookup.
struct ModuleExport {
    const char* name;
    const char* symbol;
};
}
