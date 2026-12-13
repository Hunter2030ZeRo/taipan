#include "comptime_eval.hpp"
#include <algorithm>

namespace taipan {
namespace {
using namespace ct;

Frame environment(const ComptimeBindings& bindings) {
    Frame frame;
    frame.parameters = bindings;
    for (auto& [name, arg] : bindings)
        if (!arg.value_type.empty()) frame.locals.emplace(name, Binding{Evaluator::parameter(arg), true});
    return frame;
}

// Rewrite individual reads, not their parents. Typed literal nodes preserve
// narrow and unsigned widths even when a use has no expected type.
struct Prepare {
    Ast& ast;
    Evaluator evaluator;

    explicit Prepare(Ast& ast) : ast(ast), evaluator(ast) { evaluator.load_globals(); }

    AstExpr materialize(const Value& value, Span span) {
        evaluator.charge(span, 1 + value.text.size());
        const auto& type = value.type;
        if (type.name == "bool") return {AstBoolExpr{value.bits != 0}, span, type};
        if (type.name == "char") return {AstCharExpr{static_cast<std::uint32_t>(value.bits)}, span, type};
        if (integer(type.name)) return {AstIntegerExpr{spelling(value.scalar_value(span))}, span, type};
        if (floating(type.name)) return {AstFloatExpr{spelling(value.scalar_value(span))}, span, type};
        // Buffer bytes are length-delimited and may contain invalid UTF-8.
        if (type.name == "str" || type.name == "Buffer") return {AstStringExpr{value.text}, span, type};
        if (type.name == "None") return {AstNoneExpr{}, span};
        std::vector<AstExprId> children;
        for (auto& field : value.fields) children.push_back(ast.add_expr(materialize(field, span)));
        // Only the active elements cross the boundary. constant_type distinguishes
        // these closed payload lists from source-level array literals.
        if (type.name == "Array" || type.name == "Vec" || type.name == "Optional")
            return {AstArrayExpr{std::move(children)}, span, type};
        if (type.name == "Slice") {
            auto owned = ast.add_expr({AstArrayExpr{std::move(children)}, span, AstNamedType{"Vec", span, type.arguments}});
            return {AstSliceExpr{owned, {}, {}, {}}, span, type};
        }
        auto callee = ast.add_expr({AstNameExpr{type.name}, span});
        if (!type.arguments.empty()) callee = ast.add_expr({AstTypeApplyExpr{callee, type.arguments}, span});
        if (const auto* e = evaluator.enumeration(type.name))
            callee = ast.add_expr({AstMemberExpr{callee, e->variants.at(value.bits).name}, span});
        return {AstCallExpr{callee, std::move(children)}, span, type};
    }

    void check_mutation(const Frame& frame, AstExprId root, Span span, bool storage_method = false) const {
        for (;;) {
            const auto& kind = ast.expr(root).kind;
            if (auto* member = std::get_if<AstMemberExpr>(&kind)) root = member->object;
            else if (auto* index = std::get_if<AstIndexExpr>(&kind)) root = index->object;
            else break;
        }
        if (const auto* name = std::get_if<AstNameExpr>(&ast.expr(root).kind))
            if (const auto* b = evaluator.lookup(frame, name->name); b && (!storage_method || storage(b->value.type.name)))
                fail(span, "cannot modify a comptime binding: " + name->name);
    }

    void expression(Frame& frame, AstExprId id) {
        // Materialization can grow the expression arena.
        const auto span = ast.expr(id).span;
        if (const auto* name = std::get_if<AstNameExpr>(&ast.expr(id).kind)) {
            if (const auto* binding = evaluator.lookup(frame, name->name)) {
                auto value = materialize(binding->value, span);
                ast.edit_expr(id) = std::move(value);
            }
            return;
        }
        auto kind = ast.expr(id).kind;
        auto child = [&](AstExprId expr) { expression(frame, expr); };
        std::visit([&](auto& node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (requires { node.operand; }) child(node.operand);
            else if constexpr (std::is_same_v<T, AstBinaryExpr>) { child(node.lhs); child(node.rhs); }
            else if constexpr (std::is_same_v<T, AstCallExpr>) {
                if (const auto* member = std::get_if<AstMemberExpr>(&ast.expr(node.callee).kind);
                    member && (member->name == "append" || member->name == "pop" || member->name == "write"))
                    check_mutation(frame, member->object, span, true);
                child(node.callee);
                for (auto arg : node.arguments) child(arg);
            } else if constexpr (std::is_same_v<T, AstTypeApplyExpr>) {
                const auto* name = std::get_if<AstNameExpr>(&ast.expr(node.object).kind);
                AstNamedType application{name ? name->name : "", span, node.arguments};
                node.arguments = evaluator.resolve(frame, std::move(application)).arguments;
                ast.edit_expr(id).kind = node;
            } else if constexpr (std::is_same_v<T, AstMemberExpr>) child(node.object);
            else if constexpr (std::is_same_v<T, AstIndexExpr>) { child(node.object); child(node.index); }
            else if constexpr (std::is_same_v<T, AstSliceExpr>) {
                child(node.object);
                for (auto value : {node.start, node.stop, node.step}) if (value) child(*value);
            } else if constexpr (std::is_same_v<T, AstArrayExpr>) {
                for (auto value : node.elements) child(value);
            } else if constexpr (std::is_same_v<T, AstLambdaExpr>) {
                // Closure conversion has already created parameters for the
                // captured values. Their initializers are folded at the capture site.
                for (auto& p : node.parameters) if (!p.capture) check_name(frame, p.name, p.span);
                child(node.body);
            }
        }, kind);
    }

    void check_name(const Frame& frame, const std::string& name, Span span) const {
        if (evaluator.lookup(frame, name)) fail(span, "cannot shadow or reassign a comptime binding: " + name);
    }

    void body(Frame& frame, std::vector<AstStmtId>& statements, std::set<std::string> runtime) {
        std::vector<AstStmtId> retained;
        std::vector<std::string> locals;
        auto expr = [&](AstExprId id) { expression(frame, id); };
        auto nested = [&](auto& ids) { body(frame, ids, runtime); };
        for (auto id : statements) {
            auto& stmt = ast.edit_stmt(id);
            const auto span = stmt.span;
            if (auto* var = std::get_if<AstVariableStmt>(&stmt.kind)) {
                check_name(frame, var->name, span);
                if (var->comptime) {
                    if (runtime.contains(var->name)) fail(span, "duplicate local " + var->name);
                    evaluator.declare(frame, *var, span);
                    locals.push_back(var->name);
                    continue;
                }
                runtime.insert(var->name);
                var->type = evaluator.resolve(frame, var->type);
                expr(var->initializer);
            } else if (const auto* region = std::get_if<AstComptimeStmt>(&stmt.kind)) {
                if (evaluator.block(frame, region->body).exit != Exit::Next)
                    fail(span, "control flow cannot leave a comptime block");
                continue;
            } else if (auto* assign = std::get_if<AstAssignStmt>(&stmt.kind)) {
                check_name(frame, assign->name, span);
                expr(assign->value);
            } else if (auto* field = std::get_if<AstFieldAssignStmt>(&stmt.kind)) {
                check_mutation(frame, field->target, span);
                expr(field->target); expr(field->value);
            } else if (auto* store = std::get_if<AstPointerAssignStmt>(&stmt.kind)) {
                check_mutation(frame, store->pointer, span);
                expr(store->pointer); expr(store->value);
            } else if (auto* ret = std::get_if<AstReturnStmt>(&stmt.kind)) {
                if (ret->value) expr(*ret->value);
            } else if (auto* call = std::get_if<AstExprStmt>(&stmt.kind)) expr(call->value);
            else if (auto* branch = std::get_if<AstIfStmt>(&stmt.kind)) {
                expr(branch->condition); nested(branch->yes); nested(branch->no);
            } else if (auto* loop = std::get_if<AstForStmt>(&stmt.kind)) {
                check_name(frame, loop->name, span);
                expr(loop->iterable);
                auto names = runtime;
                names.insert(loop->name);
                body(frame, loop->body, std::move(names));
                nested(loop->otherwise);
            } else if (auto* loop = std::get_if<AstWhileStmt>(&stmt.kind)) {
                expr(loop->condition); nested(loop->body); nested(loop->otherwise);
            } else if (auto* match = std::get_if<AstMatchStmt>(&stmt.kind)) {
                expr(match->value);
                for (auto& arm : match->arms) {
                    auto names = runtime;
                    auto bind = [&](const std::string& name) {
                        if (name == "_") return;
                        check_name(frame, name, arm.span);
                        names.insert(name);
                    };
                    for (const auto& name : arm.pattern.fields) bind(name);
                    if (arm.pattern.kind == AstPattern::Kind::Binding) bind(arm.pattern.name);
                    body(frame, arm.body, std::move(names));
                }
            } else if (auto* guard = std::get_if<AstWithStmt>(&stmt.kind)) {
                expr(guard->context);
                check_name(frame, guard->name, span);
                auto names = runtime;
                names.insert(guard->name);
                body(frame, guard->body, std::move(names));
            } else if (auto* unsafe = std::get_if<AstUnsafeStmt>(&stmt.kind)) nested(unsafe->body);
            retained.push_back(id);
        }
        for (auto& name : locals) frame.locals.erase(name);
        statements = std::move(retained);
    }

    void function(AstFunction& fn, const ComptimeBindings& bindings = {}) {
        Frame frame = environment(bindings);
        std::set<std::string> runtime;
        for (auto& p : fn.parameters) {
            check_name(frame, p.name, p.span);
            runtime.insert(p.name);
            p.type = evaluator.resolve(frame, p.type);
        }
        fn.return_type = evaluator.resolve(frame, fn.return_type);
        body(frame, fn.body, std::move(runtime));
    }

    void program() {
        // Store closed initializers only. A generic instance must never
        // re-run top-level assertions or the original function calls.
        std::vector<AstStmtId> constants;
        for (auto id : ast.comptime) {
            auto& stmt = ast.edit_stmt(id);
            if (auto* var = std::get_if<AstVariableStmt>(&stmt.kind)) {
                if (std::ranges::any_of(ast.enums(), [&](auto& e) { return e.name == var->name; }) ||
                    std::ranges::any_of(ast.protocols(), [&](auto& p) { return p.name == var->name; }))
                    fail(stmt.span, "duplicate declaration " + var->name);
                const auto& value = evaluator.globals.at(var->name).value;
                var->initializer = ast.add_expr(materialize(value, stmt.span));
                var->type = value.type;
                constants.push_back(id);
            }
        }
        ast.comptime = std::move(constants);
        auto functions = ast.functions();
        auto structures = ast.structures();
        auto enums = ast.enums();
        auto protocols = ast.protocols();
        Frame frame;
        for (auto& s : structures) if (s.generics.empty()) {
            for (auto& field : s.fields) field.type = evaluator.resolve(frame, field.type);
            for (auto& attr : s.attributes) if (attr.name == "follows")
                for (auto arg : attr.arguments) expression(frame, arg);
        }
        for (auto& e : enums) if (e.generics.empty())
            for (auto& v : e.variants) for (auto& field : v.fields) field.type = evaluator.resolve(frame, field.type);
        for (auto& p : protocols) if (p.generics.empty())
            for (auto& req : p.requirements) function(req);
        for (auto& fn : functions)
            if (fn.generics.empty() && (!fn.owner || structures.at(fn.owner->value).generics.empty())) function(fn);
        ast.set_declarations(std::move(functions), std::move(structures), std::move(enums), std::move(protocols));
    }
};
}

bool comptime_scalar(const AstNamedType& type) {
    return type.arguments.empty() && !type.pointers && ct::scalar(type.name) && !ct::floating(type.name);
}

AstNamedType comptime_argument(const Ast& ast, AstNamedType arg, const AstNamedType& expected, const ComptimeBindings& bindings) {
    ct::Evaluator evaluator(ast);
    if (arg.value_type.empty()) evaluator.load_globals();
    auto frame = environment(bindings);
    return evaluator.argument(frame, std::move(arg), expected);
}

AstNamedType comptime_type(const Ast& ast, AstNamedType type, const ComptimeBindings& bindings) {
    if (!ast.has_comptime || (!type.value_expr && type.arguments.empty() && bindings.empty())) return type;
    ct::Evaluator evaluator(ast);
    evaluator.load_globals();
    auto frame = environment(bindings);
    return evaluator.resolve(frame, std::move(type));
}

void prepare_comptime(Ast& ast, AstFunction& function, const ComptimeBindings& bindings) {
    if (ast.has_comptime) Prepare(ast).function(function, bindings);
}

void prepare_comptime(Ast& ast) {
    if (ast.has_comptime) Prepare(ast).program();
}
} // namespace taipan
