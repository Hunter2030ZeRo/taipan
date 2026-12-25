#pragma once

#include <functional>
#include <unordered_map>
#include <map>
#include <optional>
#include <vector>

#include "taipan/semantic/types.hpp"
#include "taipan/syntax/ast.hpp"
#include "taipan/semantic/symbols.hpp"
#include "taipan/foreign_contracts.hpp"
#include "taipan/support/ids.hpp"
#include "taipan/support/span.hpp"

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
    std::optional<AstStructId> constructor{};
    std::optional<std::uint32_t> field{};
    bool receiver_call{};
    std::optional<TypeId> type_argument{};
    std::optional<AstFunctionId> vector_method{};
};

struct VariableInfo {
    SymbolId symbol;
    TypeId type;
};

struct FieldPlaceInfo {
    SymbolId root;
    TypeId type;
    std::vector<std::uint32_t> fields;
};
struct ValueProjection {
    std::optional<AstExprId> index;
    std::uint32_t field{};
    TypeId type;
    Span span;
};
struct ArrayAssignmentInfo { AstExprId root; std::vector<ValueProjection> projections; };

struct RangeInfo {
    TypeId element_type;
    std::vector<AstExprId> arguments;
    bool check_step{};
};

enum class ExecutorMode { Local = 0, Pool = 1, Thread = 2 };
struct ExecutorInfo {
    ExecutorMode mode;
    std::optional<AstExprId> workers;
};
struct TaskInfo {
    AstFunctionId function;
    std::vector<AstExprId> arguments;
    AstExprId executor;
};

struct FieldInfo {
    std::string name;
    TypeId type;
    Span span;
};
struct StructInfo {
    AstStructId id;
    TypeId type;
    std::vector<FieldInfo> fields;
    std::map<std::string, AstFunctionId> methods;
};
struct ProtoRequirement {
    std::string name;
    FunctionSymbol signature;
    Span span;
};
struct ProtoInfo {
    AstProtoId id;
    TypeId self_type;
    std::vector<ProtoRequirement> requirements;
};
struct ConstructInfo {
    AstStructId structure;
    std::vector<std::uint32_t> fields;
};

struct EnumVariantInfo { std::string name; std::vector<FieldInfo> fields; };
struct EnumInfo {
    AstEnumId id;
    TypeId type;
    std::vector<EnumVariantInfo> variants;
    bool standard_result{};
};
struct EnumConstructInfo { TypeId type; std::uint32_t variant; };
struct PatternBinding { std::string name; VariableInfo variable; std::optional<std::uint32_t> field; Span span; };
struct MatchArmInfo { std::optional<std::uint32_t> tag; std::vector<PatternBinding> bindings; };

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
    bool mutates_receiver{};
    bool test{};
    std::vector<ForeignParameterContract> foreign_contracts{};
};

struct SemanticModel {
    TypeStore types;
    std::map<AstExprId, ExpressionInfo> expressions;
    std::map<AstExprId, std::uint64_t> integer_literals;
    std::map<AstStmtId, VariableInfo> variables;
    std::map<AstStmtId, VariableInfo> assignments;
    std::map<AstStmtId, FieldPlaceInfo> field_assignments;
    std::map<AstStmtId, ArrayAssignmentInfo> array_assignments;
    std::map<AstExprId, TypeId> array_iterations;
    std::map<AstExprId, FieldPlaceInfo> receiver_writes;
    std::map<AstExprId, FieldPlaceInfo> addresses;
    std::map<AstExprId, RangeInfo> ranges;
    std::map<AstExprId, ExecutorInfo> executors;
    std::map<AstExprId, TaskInfo> tasks;
    // Explicit join call to the local Task receiver, including its binding.
    std::map<AstExprId, AstExprId> task_joins;
    std::map<AstExprId, ConstructInfo> constructors;
    std::map<AstExprId, EnumConstructInfo> enum_constructors;
    std::map<AstExprId, TypeId> optional_promotions;
    std::map<AstExprId, TypeId> narrowed_reads;
    std::map<AstStmtId, std::vector<MatchArmInfo>> matches;
    std::vector<EnumInfo> enums;
    std::vector<StructInfo> structures;
    std::vector<ProtoInfo> protocols;
    std::vector<ProtoConformance> conformances;
    // Pre-specialisation member expression -> protocol requirement or method declaration.
    std::map<Span, Span> generic_method_uses;
    // Only visible to postconditions. Parameters keep their entry values.
    std::map<AstFunctionId, SymbolId> contract_results;
    std::vector<FunctionInfo> functions;
};

// A host may replay body facts after parameters and attributes have been
// checked. Declaration checks and interprocedural effects always run.
using FunctionTable = std::unordered_map<std::string, FunctionSymbol>;
using BodyReplay = std::function<bool(const Ast&, const FunctionInfo&, const FunctionTable&,
                                      SemanticModel&, std::uint32_t&)>;

}
