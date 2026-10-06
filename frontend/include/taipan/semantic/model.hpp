#pragma once

#include <map>
#include <optional>
#include <vector>

#include "taipan/semantic/types.hpp"
#include "taipan/semantic/symbols.hpp"
#include "taipan/support/ids.hpp"

namespace taipan {

enum class AccessMode { Inferred, Let, InOut, Sink };
enum class EvaluationStage { Runtime, Comptime };

struct LifetimeDependency {
    std::vector<SymbolId> inputs;
};

struct ExpressionInfo {
    TypeId type;
    std::optional<SymbolId> symbol;
    std::optional<AstFunctionId> function;
    std::optional<BuiltinId> builtin{};
};

struct VariableInfo {
    SymbolId symbol;
    TypeId type;
};

struct ParameterInfo {
    SymbolId symbol;
    TypeId type;
    AccessMode access{AccessMode::Inferred};
};

struct FunctionInfo {
    AstFunctionId id;
    std::vector<ParameterInfo> parameters;
    TypeId return_type;
    EvaluationStage stage{EvaluationStage::Runtime};
    LifetimeDependency lifetime;
    bool no_alloc{};
    bool inline_hint{};
};

struct SemanticModel {
    TypeStore types;
    std::map<AstExprId, ExpressionInfo> expressions;
    std::map<AstStmtId, VariableInfo> variables;
    std::vector<FunctionInfo> functions;
};

}
