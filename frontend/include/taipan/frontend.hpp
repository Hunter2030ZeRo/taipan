#pragma once

#include <string_view>
#include "taipan/syntax/ast.hpp"
#include "taipan/semantic/model.hpp"

namespace taipan {

struct FrontendResult {
    Ast ast;
    SemanticModel semantics;
};

[[nodiscard]] FrontendResult analyze_source(std::string_view source);

}
