#pragma once
#include "taipan/syntax/ast.hpp"
#include <map>

namespace taipan {
using ComptimeBindings = std::map<std::string, AstNamedType>;

bool comptime_scalar(const AstNamedType& type);
AstNamedType comptime_argument(const Ast& ast, AstNamedType argument, const AstNamedType& expected,
                               const ComptimeBindings& bindings = {});
AstNamedType comptime_type(const Ast& ast, AstNamedType type, const ComptimeBindings& bindings = {});

// Run before ordinary checking and again for each concrete function. Folded
// constants keep their source span and type, and never carry runtime handles.
void prepare_comptime(Ast& ast);
void prepare_comptime(Ast& ast, AstFunction& function, const ComptimeBindings& bindings = {});
}
