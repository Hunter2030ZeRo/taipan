#pragma once

#include <string_view>
#include "taipan/syntax/ast.hpp"
#include "taipan/semantic/model.hpp"
#include "taipan/foreign.hpp"
#include "taipan/modules.hpp"

namespace taipan {

struct FrontendResult {
    Ast ast;
    SemanticModel semantics;
    SourceMap sources;
};

[[nodiscard]] FrontendResult analyze_source(std::string_view source, const ForeignResolver& resolver = {}, const ModuleOptions& modules = {},
                                            const BodyReplay& replay = {});

}
