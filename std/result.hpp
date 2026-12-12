#pragma once

#include "taipan/syntax/ast.hpp"

namespace taipan {
// A prelude declaration. It follows the same specialization, layout, match
// and resource rules as a source enum. No runtime support is required.
inline AstEnum standard_result() {
    return {"Result", {
        {"Ok", {{"value", {"T", {}}, {}}}, {}},
        {"Err", {{"error", {"E", {}}, {}}}, {}}
    }, {}, {{"T", {}, {}}, {"E", {}, {}}}};
}
}
