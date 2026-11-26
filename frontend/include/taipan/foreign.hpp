#pragma once

#include <functional>
#include <string>
#include <vector>
#include "taipan/syntax/ast.hpp"

namespace taipan {
// Host-provided declarations keep Clang and filesystem/process policy out of the frontend.
struct ForeignParameter { std::string type; bool c_string{}; };
struct ForeignFunction {
    std::string name, symbol, result;
    std::vector<ForeignParameter> parameters;
    std::vector<ForeignParameterContract> contracts{};
};
struct ForeignAlias { std::string name, type, identity{}; }; // An empty type denotes an opaque C type.
struct ForeignUnsupported { std::string name, reason; };
struct ForeignConstant {
    std::string name, text;
    ForeignConstant() = default;
    ForeignConstant(std::string name, std::int64_t value) : name(std::move(name)), text(std::to_string(value)) {}
    ForeignConstant(std::string name, std::string text) : name(std::move(name)), text(std::move(text)) {}
};
struct ForeignModule {
    std::vector<ForeignAlias> types;
    std::vector<ForeignFunction> functions;
    std::vector<ForeignUnsupported> unsupported;
    std::vector<ForeignConstant> constants;
};
using ForeignResolver = std::function<ForeignModule(const AstImport&)>;
void resolve_imports(Ast& ast, const ForeignResolver& resolver);
}
