#include "driver/stages.hpp"
#include "driver/codec.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"

#include <algorithm>

namespace taipan {
using incremental::digest;
using snapshot::Reader;
using snapshot::Writer;

StageCache::StageCache(IncrementalCodegen& stats, bool enabled, bool freestanding) : stats_(stats) {
    if (enabled) store_.dir = incremental::cache_directory(freestanding);
}

void StageCache::save(const std::string& key, const std::string& data) {
    if (!store_.write(key, data)) ++stats_.write_errors;
}

// Cache only parser output. Source relocation, module selection, foreign
// resolution, comptime and specialization run against the current graph.
Ast StageCache::parse(std::string_view source) {
    const auto key = digest("parse-v1", source);
    const auto data = store_.read(key);
    if (!data.empty()) try {
        Reader reader{data};
        Ast ast;
        std::vector<AstExpr> expressions;
        std::vector<AstStmt> statements;
        std::vector<AstFunction> functions;
        std::vector<AstStruct> structures;
        std::vector<AstEnum> enums;
        std::vector<AstProto> protocols;
        reader(ast.has_comptime, ast.comptime, ast.imports, ast.module_imports,
               expressions, statements, functions, structures, enums, protocols);
        reader.finish();
        for (auto& item : expressions) (void)ast.add_expr(std::move(item));
        for (auto& item : statements) (void)ast.add_stmt(std::move(item));
        ast.set_declarations(std::move(functions), std::move(structures), std::move(enums), std::move(protocols));
        ++stats_.parse_hits;
        return ast;
    } catch (const snapshot::Invalid&) {}
    ++stats_.parse_misses;
    auto ast = Parser(Lexer(source).lex()).parse();
    Writer writer;
    writer(ast.has_comptime, ast.comptime, ast.imports, ast.module_imports,
           ast.expressions(), ast.statements(), ast.functions(), ast.structures(), ast.enums(), ast.protocols());
    save(key, writer.bytes);
    return ast;
}

void StageCache::configure(ModuleOptions& modules, BodyReplay& replay) {
    if (store_.dir.empty()) return;
    modules.parse = [this](std::string_view source) { return parse(source); };
    replay = [this](const Ast& ast, const FunctionInfo& info, const FunctionTable& functions,
                        SemanticModel& model, std::uint32_t& next) {
        if (model.functions.empty() || bodies_.size() != ast.functions().size()) {
            // A generic restart discards all IDs and side tables.
            bodies_.clear();
            bodies_.resize(ast.functions().size());
            stats_.semantic_hits = 0;
            Writer declarations;
            declarations(ast.structures().size());
            for (const auto& type : ast.structures()) declarations(type.name);
            for (const auto& fn : ast.functions()) {
                // Runtime symbol collision checks depend on other declarations.
                declarations(fn.name, fn.owner, fn.foreign);
            }
            environment_ = digest("declarations", declarations.bytes);
        }
        return this->replay(ast, info, functions, model, next);
    };
}

namespace {
bool scalar(const TypeStore& types, TypeId id) {
    return types.is_numeric(id) || id == types.boolean() || id == types.character();
}

// The replayable subset has no implicit calls, synthetic temporaries, type
// interning or dependencies on generic substitutions. Include the actual
// resolved nodes, not a source substring: modules rewrite names and IDs.
struct Inputs {
    const Ast& ast;
    const TypeStore& types;
    const FunctionTable& functions;
    Writer& key;
    std::vector<AstExprId>& expressions;
    std::vector<AstStmtId>& variables;
    std::vector<AstStmtId>& assignments;

    bool expression(AstExprId id) {
        const auto& expr = ast.expr(id);
        if (expr.constant_type) return false;
        expressions.push_back(id);
        key(id, expr);
        const auto& node = expr.kind;
        if (const auto* call = std::get_if<AstCallExpr>(&node)) {
            const auto* name = std::get_if<AstNameExpr>(&ast.expr(call->callee).kind);
            if (!name) return false;
            const auto found = functions.find(name->name);
            if (found == functions.end()) return false;
            const auto& signature = found->second;
            const auto& target = ast.function(signature.id);
            if (target.owner || target.foreign || !scalar(types, signature.return_type)) return false;
            for (auto param : signature.parameters) if (!scalar(types, param)) return false;
            key(signature);
            if (!expression(call->callee)) return false;
            for (auto argument : call->arguments) if (!expression(argument)) return false;
            return true;
        }
        if (const auto* op = std::get_if<AstBinaryExpr>(&node))
            return op->op != BinaryOp::And && op->op != BinaryOp::Or
                && expression(op->lhs) && expression(op->rhs);
        if (const auto* op = std::get_if<AstNegateExpr>(&node)) return expression(op->operand);
        if (const auto* op = std::get_if<AstBitNotExpr>(&node)) return expression(op->operand);
        if (const auto* op = std::get_if<AstNotExpr>(&node)) return expression(op->operand);
        return std::holds_alternative<AstNameExpr>(node) || std::holds_alternative<AstBoolExpr>(node)
            || std::holds_alternative<AstIntegerExpr>(node) || std::holds_alternative<AstFloatExpr>(node)
            || std::holds_alternative<AstCharExpr>(node);
    }

    bool statements(const std::vector<AstStmtId>& body) {
        for (const auto id : body) {
            const auto& stmt = ast.stmt(id);
            key(id, stmt);
            const auto& node = stmt.kind;
            if (const auto* var = std::get_if<AstVariableStmt>(&node)) {
                if (var->capture || var->comptime || var->type.pointers || !var->type.arguments.empty()
                    || var->type.value_expr || !expression(var->initializer)) return false;
                variables.push_back(id);
            } else if (const auto* assign = std::get_if<AstAssignStmt>(&node)) {
                if (!expression(assign->value)) return false;
                assignments.push_back(id);
            } else if (const auto* ret = std::get_if<AstReturnStmt>(&node)) {
                if (ret->value && !expression(*ret->value)) return false;
            } else if (const auto* branch = std::get_if<AstIfStmt>(&node)) {
                if (!expression(branch->condition) || !statements(branch->yes) || !statements(branch->no)) return false;
            } else if (const auto* loop = std::get_if<AstWhileStmt>(&node)) {
                if (!expression(loop->condition) || !statements(loop->body) || !statements(loop->otherwise)) return false;
            } else if (!std::holds_alternative<AstBreakStmt>(node) && !std::holds_alternative<AstContinueStmt>(node))
                return false;
        }
        return true;
    }
};

struct ExpressionFact {
    ExpressionInfo info;
    std::optional<std::uint64_t> literal;
};
}

bool StageCache::replay(const Ast& ast, const FunctionInfo& info, const FunctionTable& functions,
                        SemanticModel& model, std::uint32_t& next) {
    const auto& fn = ast.function(info.id);
    if (fn.owner || !ast.imports.empty() || !ast.foreign_types.empty() || !ast.foreign_unsupported.empty()
        || !ast.foreign_constants.empty() || !scalar(model.types, info.return_type)) return false;
    for (const auto& param : info.parameters) if (!scalar(model.types, param.type)) return false;
    auto& body = bodies_.at(info.id.value);
    body = {};
    Writer key;
    body.symbol_base = next;
    key.origin = {fn.span.start, next};
    key.relative_ids = true;
    key(environment_, fn, info);
    Inputs inputs{ast, model.types, functions, key, body.expressions, body.variables, body.assignments};
    if (!inputs.statements(fn.body)) return false;
    body.key = digest("body-v2", key.bytes);
    const auto data = store_.read(body.key);
    if (data.empty()) return false;
    // Decode the entire record before publishing any facts into the model.
    std::vector<ExpressionFact> expressions;
    std::vector<VariableInfo> variables, assignments;
    TirFunction tir;
    try {
        Reader reader{data};
        reader.origin = key.origin;
        reader(expressions, variables, assignments, tir);
        reader.finish();
    } catch (const snapshot::Invalid&) { return false; }
    if (expressions.size() != body.expressions.size() || variables.size() != body.variables.size()
        || assignments.size() != body.assignments.size() || tir.id != info.id || tir.name != fn.name
        || tir.return_type != info.return_type || tir.parameters.size() != info.parameters.size()) return false;
    for (std::size_t i = 0; i < expressions.size(); ++i) {
        const auto id = body.expressions[i];
        model.expressions.emplace(id, expressions[i].info);
        if (expressions[i].literal) model.integer_literals.emplace(id, *expressions[i].literal);
    }
    for (std::size_t i = 0; i < variables.size(); ++i)
        model.variables.emplace(body.variables[i], variables[i]);
    for (std::size_t i = 0; i < assignments.size(); ++i)
        model.assignments.emplace(body.assignments[i], assignments[i]);
    next += variables.size();
    body.tir = std::move(tir);
    ++stats_.semantic_hits;
    return true;
}

Tir StageCache::lower(const FrontendResult& frontend) {
    const auto& model = frontend.semantics;
    if (bodies_.empty()) return lower_tir(frontend.ast, model);
    auto tir = lower_tir(frontend.ast, model, [&](const FunctionInfo& info) -> std::optional<TirFunction> {
        auto& saved = bodies_.at(info.id.value).tir;
        if (!saved || saved->mutates_receiver != info.mutates_receiver) return {};
        for (std::size_t i = 0; i < info.parameters.size(); ++i)
            if (saved->parameter_access.at(i) != info.parameters[i].access) return {};
        ++stats_.tir_hits;
        return std::move(saved);
    });
    for (const auto& fn : tir.functions) {
        const auto& body = bodies_.at(fn.id.value);
        if (body.key.empty() || body.tir) continue;
        std::vector<ExpressionFact> expressions;
        std::vector<VariableInfo> variables, assignments;
        for (const auto id : body.expressions) {
            ExpressionFact fact{model.expressions.at(id), {}};
            if (auto it = model.integer_literals.find(id); it != model.integer_literals.end()) fact.literal = it->second;
            expressions.push_back(fact);
        }
        for (const auto id : body.variables) variables.push_back(model.variables.at(id));
        for (const auto id : body.assignments) assignments.push_back(model.assignments.at(id));
        if (!std::ranges::all_of(expressions, [&](const auto& e) { return e.info.function || scalar(model.types, e.info.type); })
            || !std::ranges::all_of(variables, [&](const auto& v) { return scalar(model.types, v.type); })) continue;
        Writer writer;
        writer.origin = {frontend.ast.function(fn.id).span.start, body.symbol_base};
        writer(expressions, variables, assignments, fn);
        save(body.key, writer.bytes);
    }
    return tir;
}

MemoryPlan StageCache::plan(const Tir& tir, const Analysis& analysis) {
    if (store_.dir.empty()) return plan_memory(tir, analysis);
    std::vector<std::string> pending;
    stats_.ir_keys.resize(tir.functions.size());
    auto plan = plan_memory(tir, analysis, [&](const TirFunction& fn, const FunctionMemoryPlan& memory) {
        Writer input;
        input(fn, memory.initialized_in, memory.defined_in);
        const auto key = digest("local-proof-v1", input.bytes);
        // Scalar functions have no runtime cleanup, managed origins, task
        // callbacks or nominal layouts. Bind the body to each current ABI.
        // The backend also keys the final symbols after runtime reservation.
        if (!bodies_.empty() && !bodies_[fn.id.value].key.empty() && !fn.foreign
            && std::ranges::all_of(fn.values, [&](const auto& v) { return scalar(tir.types, v.type); })
            && std::ranges::all_of(fn.places, [&](const auto& p) { return scalar(tir.types, p.type); })) {
            input(memory.places);
            for (const auto& value : fn.values) if (const auto* call = std::get_if<TirCall>(&value.kind)) {
                const auto& target = tir.functions.at(call->function.value);
                input(target.name, target.parameters, target.return_type, target.inline_hint);
            }
            stats_.ir_keys[fn.id.value] = digest("scalar-ir-v1", input.bytes);
        }
        if (store_.read(key) == "verified") {
            ++stats_.proof_hits;
            return true;
        }
        pending.push_back(key);
        return false;
    }, {entries_, {}, inferred_});
    publish(analysis, plan);
    for (const auto& key : pending) save(key, "verified");
    return plan;
}
}
