#include "comptime_eval.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/types.hpp"
#include "taipan/support/array.h"
#include <algorithm>

namespace taipan::ct {
namespace {
void check_type(const AstNamedType& type, const AstNamedType& expected, Span span) {
    if (expected.name == "auto" && !expected.pointers && expected.arguments.empty()) return;
    if (GenericContext::spelling(expected) != GenericContext::spelling(type))
        fail(span, "expected " + GenericContext::spelling(expected) + ", got " + GenericContext::spelling(type));
}

std::size_t weight(const Value& value) {
    std::size_t size = 1;
    for (const auto& child : value.fields) size += weight(child);
    return size;
}

struct Depth {
    unsigned& depth;
    Depth(unsigned& depth, Span span) : depth(depth) {
        if (++depth > 256) fail(span, "evaluation depth limit exceeded");
    }
    ~Depth() { --depth; }
};

const Ast& declarations(const Ast& ast) {
    return ast.generic_source() ? *ast.generic_source() : ast;
}

const std::vector<AstGenericParameter>* parameters(const Ast& ast, const std::string& name) {
    for (const auto& f : ast.functions()) if (!f.owner && f.name == name) return &f.generics;
    for (const auto& s : ast.structures()) if (s.name == name) return &s.generics;
    for (const auto& e : ast.enums()) if (e.name == name) return &e.generics;
    for (const auto& p : ast.protocols()) if (p.name == name) return &p.generics;
    return nullptr;
}
}

Scalar Value::scalar_value(Span span) const {
    if (!comptime_scalar(type)) fail(span, "expected an integer, bool or char");
    return {type.name, bits};
}

void Evaluator::charge(Span span, std::size_t cost) {
    if (cost > remaining_) fail(span, "evaluation step or value size limit exceeded");
    remaining_ -= cost;
}

Value Evaluator::scalar_value(Scalar value, Span span) {
    return {{std::move(value.type), span}, value.bits};
}

Value Evaluator::parameter(const AstNamedType& arg) {
    return scalar_value(literal(arg.name, arg.value_type, arg.span), arg.span);
}

const Binding* Evaluator::lookup(const Frame& frame, const std::string& name) const {
    if (auto it = frame.locals.find(name); it != frame.locals.end()) return &it->second;
    if (auto it = globals.find(name); it != globals.end()) return &it->second;
    return nullptr;
}

const AstFunction* Evaluator::function(const std::string& name) const {
    for (const auto& f : declarations(ast).functions()) if (!f.owner && f.name == name) return &f;
    return nullptr;
}
const AstStruct* Evaluator::structure(const std::string& name) const {
    for (const auto& s : declarations(ast).structures()) if (s.name == name) return &s;
    return nullptr;
}

AstNamedType Evaluator::argument(Frame& frame, AstNamedType arg, const AstNamedType& expected) {
    if (!comptime_scalar(expected)) fail(expected.span, "a value parameter requires an integer, bool or char type");
    if (!arg.value_type.empty()) {
        if (arg.value_type != expected.name) fail(arg.span, "expected " + expected.name + ", got " + arg.value_type);
        return arg;
    }
    Scalar result;
    if (arg.value_expr) {
        result = eval(frame, *arg.value_expr, expected).scalar_value(arg.span);
    } else {
        const auto* binding = lookup(frame, arg.name);
        if (!binding || arg.pointers || !arg.arguments.empty())
            fail(arg.span, "expected a compile-time value of type " + expected.name + ", got " + arg.name);
        check_type(binding->value.type, expected, arg.span);
        result = binding->value.scalar_value(arg.span);
    }
    AstNamedType canonical{spelling(result), arg.span};
    canonical.value_type = expected.name;
    return canonical;
}

AstNamedType Evaluator::resolve(Frame& frame, AstNamedType type) {
    if (!type.value_type.empty()) return type;
    if (auto it = frame.parameters.find(type.name); it != frame.parameters.end()) {
        auto actual = it->second;
        actual.pointers += type.pointers;
        actual.span = type.span;
        return actual;
    }
    if (type.name == "Array" && type.value_expr) {
        const auto span = ast.expr(*type.value_expr).span;
        const auto value = eval(frame, *type.value_expr).scalar_value(span);
        if (!integer(value.type) || negative(value) || value.bits > INT64_MAX)
            fail(span, "array length must be a nonnegative integer in the i64 range");
        type.array_length = value.bits;
        type.value_expr.reset();
    }
    const auto* params = type.arguments.empty() ? nullptr : parameters(declarations(ast), type.name);
    for (std::size_t i = 0; i < type.arguments.size(); ++i) {
        auto& arg = type.arguments[i];
        if (params && i < params->size() && (*params)[i].comptime) {
            const auto& p = (*params)[i];
            if (!p.bound) fail(p.span, "missing value parameter type");
            arg = argument(frame, arg, *p.bound);
        } else {
            if ((arg.value_expr && arg.name.empty()) || !arg.value_type.empty())
                fail(arg.span, "expected a type argument, got a value");
            arg = resolve(frame, arg);
        }
    }
    return type;
}

std::size_t Evaluator::field(const Value& value, const std::string& name, Span span) const {
    if (const auto* s = structure(value.type.name))
        for (std::size_t i = 0; i < s->fields.size(); ++i)
            if (s->fields[i].name == name && i < value.fields.size()) return i;
    fail(span, "unknown field " + name);
}

std::size_t Evaluator::index(Frame& frame, const Value& value, AstExprId key) {
    const auto span = ast.expr(key).span;
    if (value.type.name != "Array") fail(span, "indexing requires a fixed array");
    const auto input = eval(frame, key).scalar_value(span);
    static const TypeStore types;
    const auto type = types.named_integer(input.type);
    std::uint64_t result{};
    if (!type || !taipan_array_index(input.bits, types.integer_width(*type), types.integer_signed(*type), value.fields.size(), &result))
        fail(span, "invalid array index or index out of bounds");
    return result;
}

// Contextual literals adopt the type of their typed peer, including a
// function's declared result, without evaluating that operand twice.
std::string Evaluator::hint(const Frame& frame, AstExprId id) const {
    const auto& expr = ast.expr(id);
    if (expr.constant_type) return expr.constant_type->name;
    if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
        if (auto* binding = lookup(frame, name->name)) return binding->value.type.name;
    }
    if (auto* call = std::get_if<AstCallExpr>(&expr.kind)) {
        const auto& kind = ast.expr(call->callee).kind;
        const auto* applied = std::get_if<AstTypeApplyExpr>(&kind);
        if (auto* name = std::get_if<AstNameExpr>(applied ? &ast.expr(applied->object).kind : &kind)) {
            if (name->name == "core.mem::size_of" || name->name == "core.mem::align_of") return "usize";
            if (auto* f = function(name->name)) {
                if (std::ranges::any_of(f->generics, [&](auto& p) { return p.name == f->return_type.name; })) return {};
                return f->return_type.name;
            }
            if (scalar(name->name)) return name->name;
            if (name->name == "len" || name->name == "int" || name->name == "ord") return "i64";
        }
    }
    if (auto* index = std::get_if<AstIndexExpr>(&expr.kind)) {
        if (auto* name = std::get_if<AstNameExpr>(&ast.expr(index->object).kind))
            if (auto* b = lookup(frame, name->name); b && b->value.type.name == "Array")
                return b->value.type.arguments.front().name;
    }
    if (auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
        if (auto* s = structure(hint(frame, member->object)))
            for (auto& f : s->fields) if (f.name == member->name) return f.type.name;
    }
    if (auto* op = std::get_if<AstBinaryExpr>(&expr.kind)) {
        if (is_comparison(op->op) || op->op == BinaryOp::And || op->op == BinaryOp::Or) return "bool";
        const auto left = hint(frame, op->lhs);
        if (!left.empty() || op->op == BinaryOp::ShiftLeft || op->op == BinaryOp::ShiftRight) return left;
        return hint(frame, op->rhs);
    }
    if (auto* op = std::get_if<AstNegateExpr>(&expr.kind)) return hint(frame, op->operand);
    if (auto* op = std::get_if<AstBitNotExpr>(&expr.kind)) return hint(frame, op->operand);
    return {};
}

Value Evaluator::eval(Frame& frame, AstExprId id, AstNamedType expected) {
    const auto& expr = ast.expr(id);
    Depth depth(depth_, expr.span);
    charge(expr.span);
    auto value = evaluate(frame, expr, expr.constant_type.value_or(expected));
    check_type(value.type, expected, expr.span);
    return value;
}

Value Evaluator::evaluate(Frame& frame, const AstExpr& expr, const AstNamedType& expected) {
    const auto span = expr.span;
    const auto& node = expr.kind;
    auto wrap = [&](Scalar s) { return scalar_value(std::move(s), span); };
    if (const auto* n = std::get_if<AstIntegerExpr>(&node))
        return wrap(literal(n->text, integer(expected.name) ? expected.name : "i64", span));
    if (const auto* b = std::get_if<AstBoolExpr>(&node)) return wrap({"bool", b->value});
    if (const auto* c = std::get_if<AstCharExpr>(&node)) return wrap({"char", c->value});
    if (const auto* name = std::get_if<AstNameExpr>(&node)) {
        const auto* local = lookup(frame, name->name);
        if (!local) fail(span, "unknown or runtime-dependent value '" + name->name + "'");
        charge(span, weight(local->value));
        return local->value;
    }
    if (const auto* op = std::get_if<AstBinaryExpr>(&node)) {
        if (op->op == BinaryOp::And || op->op == BinaryOp::Or) {
            auto left = eval(frame, op->lhs, {"bool", span});
            if (bool(left.bits) == (op->op == BinaryOp::Or)) return left;
            return eval(frame, op->rhs, {"bool", span});
        }
        const bool shift = op->op == BinaryOp::ShiftLeft || op->op == BinaryOp::ShiftRight;
        auto type = hint(frame, op->lhs);
        if (type.empty() && !shift) type = hint(frame, op->rhs);
        if (type.empty() && !is_comparison(op->op) && integer(expected.name)) type = expected.name;
        const auto lhs = eval(frame, op->lhs, {type.empty() ? "auto" : type, span}).scalar_value(span);
        const auto rhs = eval(frame, op->rhs, {shift ? "auto" : lhs.type, span}).scalar_value(span);
        return wrap(binary(op->op, lhs, rhs, span));
    }
    if (const auto* op = std::get_if<AstNegateExpr>(&node))
        return wrap(negate(eval(frame, op->operand, expected).scalar_value(span), span));
    if (const auto* op = std::get_if<AstBitNotExpr>(&node))
        return wrap(bit_not(eval(frame, op->operand, expected).scalar_value(span), span));
    if (const auto* op = std::get_if<AstNotExpr>(&node))
        return wrap({"bool", !eval(frame, op->operand, {"bool", span}).bits});
    if (const auto* call_expr = std::get_if<AstCallExpr>(&node)) return call(frame, *call_expr, span, expected);
    if (const auto* array = std::get_if<AstArrayExpr>(&node)) {
        AstNamedType element{"auto", span};
        if (expected.name == "Array" && expected.arguments.size() == 1) element = expected.arguments.front();
        else if (array->elements.empty()) fail(span, "empty array requires a type context");
        else for (auto item : array->elements) {
            const auto candidate = hint(frame, item);
            if (scalar(candidate)) { element.name = candidate; break; }
        }
        Value value{{"Array", span}};
        for (auto item : array->elements) {
            value.fields.push_back(eval(frame, item, element));
            element = value.fields.back().type;
        }
        value.type.arguments.push_back(element);
        value.type.array_length = value.fields.size();
        return value;
    }
    if (const auto* read = std::get_if<AstIndexExpr>(&node)) {
        auto value = eval(frame, read->object);
        return std::move(value.fields.at(index(frame, value, read->index)));
    }
    if (const auto* read = std::get_if<AstMemberExpr>(&node)) {
        auto value = eval(frame, read->object);
        return std::move(value.fields.at(field(value, read->name, span)));
    }
    fail(span, "unsupported expression or runtime effect during evaluation");
}

Value Evaluator::construct(Frame& frame, const AstStruct& s, const AstCallExpr& call, Span span,
                           const AstTypeApplyExpr* applied, const AstNamedType& expected) {
    if (s.fields.size() != call.arguments.size()) fail(span, "incorrect field count for " + s.name);
    Value value{{s.name, span}};
    std::vector<bool> assigned(s.fields.size());
    value.fields.resize(s.fields.size());
    const bool named = !call.argument_names.empty() && !call.argument_names.front().empty();
    std::vector<std::size_t> slots;
    for (std::size_t i = 0; i < s.fields.size(); ++i) {
        if (!call.argument_names.empty() && named == call.argument_names[i].empty())
            fail(span, "cannot mix named and positional fields");
        const auto slot = named ? field(value, call.argument_names[i], span) : i;
        if (assigned[slot]) fail(span, "duplicate constructor field");
        assigned[slot] = true;
        slots.push_back(slot);
    }
    Frame fields;
    std::vector<std::optional<Value>> evaluated(s.fields.size());
    if (!s.generics.empty() && !applied && expected.name != s.name) {
        // A constructor has the same inference problem as a function whose
        // formal arguments are the fields in source argument order.
        AstFunction constructor;
        constructor.generics = s.generics;
        for (auto slot : slots) {
            const auto& f = s.fields[slot];
            constructor.parameters.push_back({f.name, f.type, f.span});
        }
        infer_call(frame, constructor, call.arguments, {"auto", span}, fields.parameters, evaluated);
        for (const auto& p : s.generics) {
            const auto it = fields.parameters.find(p.name);
            if (it == fields.parameters.end()) fail(span, "cannot infer generic parameter " + p.name);
            value.type.arguments.push_back(it->second);
        }
    } else if (applied) {
        value.type = resolve(frame, {s.name, span, applied->arguments});
    } else if (expected.name == s.name) value.type = expected;
    if (s.generics.size() != value.type.arguments.size() || value.type.pointers)
        fail(span, "incorrect generic arguments for " + s.name);
    for (std::size_t i = 0; i < s.generics.size(); ++i) {
        const auto& arg = value.type.arguments[i];
        const auto& p = s.generics[i];
        fields.parameters.emplace(p.name, arg);
        if (p.comptime) fields.locals.emplace(p.name, Binding{parameter(arg), true});
    }
    // Also validate fields which a particular call never projects, including
    // managed resources and protocol constraints on the concrete instance.
    (void)layout(frame, value.type);
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto slot = slots[i];
        const auto type = resolve(fields, s.fields[slot].type);
        if (evaluated[i]) {
            check_type(evaluated[i]->type, type, ast.expr(call.arguments[i]).span);
            value.fields[slot] = std::move(*evaluated[i]);
        } else value.fields[slot] = eval(frame, call.arguments[i], type);
    }
    return value;
}

// Static shapes and the expected return type constrain literals before they
// default to i64. If a computed argument is needed for inference, consume the
// evaluated value in the call rather than executing the expression twice.
void Evaluator::infer_call(Frame& frame, const AstFunction& target, const std::vector<AstExprId>& args,
                           const AstNamedType& expected, ComptimeBindings& bindings,
                           std::vector<std::optional<Value>>& evaluated) {
    auto observe = [&](auto&& self, const AstNamedType& formal, const AstNamedType& actual) -> void {
        if (actual.name == "auto") return;
        if (formal.name == "Array" && actual.name == "Array" && actual.array_length) {
            infer_extent(ast, target.generics, formal, *actual.array_length, actual.span, bindings);
            if (formal.arguments.size() == 1 && actual.arguments.size() == 1)
                self(self, formal.arguments.front(), actual.arguments.front());
        } else for (const auto& p : target.generics) if (!p.comptime && p.name == formal.name) {
            const auto [it, added] = bindings.emplace(p.name, actual);
            if (!added) check_type(actual, it->second, actual.span);
        }
    };
    auto inspect = [&](auto&& self, const AstNamedType& formal, AstExprId id) -> void {
        const auto& expr = ast.expr(id);
        if (auto* array = std::get_if<AstArrayExpr>(&expr.kind); array && formal.name == "Array") {
            infer_extent(ast, target.generics, formal, array->elements.size(), expr.span, bindings);
            if (formal.arguments.size() == 1 && !array->elements.empty())
                self(self, formal.arguments.front(), array->elements.front());
        } else if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
            if (auto* b = lookup(frame, name->name)) observe(observe, formal, b->value.type);
        } else if (const auto name = hint(frame, id); scalar(name)) observe(observe, formal, {name, expr.span});
    };
    observe(observe, target.return_type, expected);
    for (std::size_t i = 0; i < args.size(); ++i)
        inspect(inspect, target.parameters[i].type, args[i]);

    auto unresolved = [&](auto&& self, const AstNamedType& type) -> bool {
        if (type.name == "Array" && type.arguments.size() == 1) {
            if (type.value_expr) {
                const auto* size = std::get_if<AstNameExpr>(&ast.expr(*type.value_expr).kind);
                if (size && !bindings.contains(size->name))
                    for (const auto& p : target.generics) if (p.comptime && p.name == size->name) return true;
            }
            return self(self, type.arguments.front());
        }
        for (const auto& p : target.generics)
            if (!p.comptime && p.name == type.name) return !bindings.contains(p.name);
        return false;
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& formal = target.parameters[i].type;
        if (unresolved(unresolved, formal)) {
            evaluated[i] = eval(frame, args[i]);
            observe(observe, formal, evaluated[i]->type);
        }
    }
}

Value Evaluator::call(Frame& frame, const AstCallExpr& call, Span span, const AstNamedType& expected) {
    const auto& kind = ast.expr(call.callee).kind;
    const auto* apply = std::get_if<AstTypeApplyExpr>(&kind);
    const auto* callee = std::get_if<AstNameExpr>(apply ? &ast.expr(apply->object).kind : &kind);
    if (!callee || lookup(frame, callee->name)) fail(span, "expected a direct call to a Taipan function");
    const auto& name = callee->name;
    const auto& args = call.arguments;
    if (auto* s = structure(name)) return construct(frame, *s, call, span, apply, expected);
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "named arguments require a struct constructor");
    if (const auto* target = function(name)) {
        if (target->foreign) fail(span, "FFI call to " + name + " is forbidden");
        if (target->parameters.size() != args.size()) fail(span, "incorrect argument count for " + name);
        Frame nested;
        if (apply && target->generics.size() != apply->arguments.size())
            fail(span, "provide all generic arguments when evaluating " + name);
        for (const auto& p : target->generics) {
            if (p.comptime && (!p.bound || !comptime_scalar(*p.bound)))
                fail(p.span, "comptime parameter requires an integer, bool or char type");
            if (!p.comptime && p.bound)
                fail(span, "evaluation of generic calls with proto constraints is not supported");
        }
        try {
            std::vector<std::optional<Value>> evaluated;
            if (!apply && !target->generics.empty()) {
                evaluated.resize(args.size());
                infer_call(frame, *target, args, expected, nested.parameters, evaluated);
            }
            for (std::size_t i = 0; i < target->generics.size(); ++i) {
                const auto& p = target->generics[i];
                if (apply) {
                    const auto& a = apply->arguments[i];
                    nested.parameters.emplace(p.name, p.comptime ? argument(frame, a, *p.bound) : resolve(frame, a));
                }
                if (!nested.parameters.contains(p.name)) fail(span, "cannot infer generic parameter " + p.name);
                const auto& concrete = nested.parameters.at(p.name);
                if (p.comptime) nested.locals.emplace(p.name, Binding{parameter(concrete), true});
                else if (!comptime_scalar(concrete)) {
                    if (concrete.pointers || (concrete.name != "Array" && !structure(concrete.name)))
                        fail(span, "evaluation of generic calls requires scalar or plain aggregate type arguments");
                    (void)layout(nested, concrete);
                }
            }
            for (std::size_t i = 0; i < args.size(); ++i) {
                const auto& p = target->parameters[i];
                const auto type = resolve(nested, p.type);
                if (!evaluated.empty() && evaluated[i]) {
                    check_type(evaluated[i]->type, type, ast.expr(args[i]).span);
                    nested.locals.emplace(p.name, Binding{std::move(*evaluated[i])});
                } else nested.locals.emplace(p.name, Binding{eval(frame, args[i], type)});
            }
            nested.result = resolve(nested, target->return_type);
            auto flow = block(nested, target->body, false);
            if (flow.exit != Exit::Return && (flow.exit != Exit::Next || nested.result.name != "None"))
                fail(span, "function did not return a value");
            return std::move(flow.value);
        } catch (const DiagnosticError& error) {
            throw DiagnosticError(error.kind, std::string(error.what()) + "\n  while evaluating " + name, error.span);
        }
    }
    if (apply) {
        if ((name == "core.mem::size_of" || name == "core.mem::align_of") && args.empty() && apply->arguments.size() == 1) {
            const auto [size, alignment] = layout(frame, apply->arguments.front());
            return scalar_value({"usize", name == "core.mem::size_of" ? size : alignment}, span);
        }
        fail(span, "call to " + name + " is not allowed during evaluation");
    }
    if (name == "assert" && args.size() == 1) {
        if (!eval(frame, args.front(), {"bool", span}).bits) fail(span, "assertion failed");
        return {{"None", span}};
    }
    if (name == "len" && args.size() == 1) {
        const auto value = eval(frame, args.front());
        if (value.type.name != "Array") fail(span, "len requires a fixed array");
        return scalar_value({"i64", value.fields.size()}, span);
    }
    if (args.empty() && (name == "bool" || name == "int"))
        return scalar_value({name == "bool" ? "bool" : "i64", 0}, span);
    if ((scalar(name) || name == "int" || name == "ord") && args.size() == 1) {
        if (integer(name) && !ast.expr(args.front()).constant_type)
            if (auto* n = std::get_if<AstIntegerExpr>(&ast.expr(args.front()).kind))
                return scalar_value(literal(n->text, name, span), span);
        if (name == "bool" && std::holds_alternative<AstNoneExpr>(ast.expr(args.front()).kind))
            return scalar_value({"bool", 0}, span);
        auto value = eval(frame, args.front());
        if (name == "bool" && value.type.name == "Array")
            return scalar_value({"bool", !value.fields.empty()}, span);
        auto input = value.scalar_value(span);
        if (name == "ord") {
            if (input.type != "char") fail(span, "ord requires a char");
            return scalar_value({"i64", input.bits}, span);
        }
        return scalar_value(convert(input, name, span), span);
    }
    fail(span, "runtime or unsupported call to '" + name + "' is forbidden");
}

void Evaluator::declare(Frame& frame, const AstVariableStmt& var, Span span) {
    if (lookup(frame, var.name)) fail(span, "duplicate binding " + var.name);
    auto value = eval(frame, var.initializer, resolve(frame, var.type));
    if (value.type.name == "None") fail(span, "a binding requires a value");
    frame.locals.emplace(var.name, Binding{std::move(value), var.comptime});
}

Value& Evaluator::destination(Frame& frame, AstExprId id) {
    const auto& expr = ast.expr(id);
    if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
        auto it = frame.locals.find(name->name);
        if (it == frame.locals.end() || it->second.frozen) fail(expr.span, "cannot modify " + name->name);
        return it->second.value;
    }
    if (auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
        auto& object = destination(frame, member->object);
        return object.fields.at(field(object, member->name, expr.span));
    }
    if (auto* target = std::get_if<AstIndexExpr>(&expr.kind)) {
        auto& object = destination(frame, target->object);
        return object.fields.at(index(frame, object, target->index));
    }
    fail(expr.span, "expected a local array element or field");
}

Flow Evaluator::loop(Frame& frame, const AstForStmt& stmt, Span span) {
    const auto& iterable = ast.expr(stmt.iterable);
    const auto* range = std::get_if<AstCallExpr>(&iterable.kind);
    const auto* name = range ? std::get_if<AstNameExpr>(&ast.expr(range->callee).kind) : nullptr;
    const bool existing = frame.locals.contains(stmt.name);
    auto iteration = [&](Value item) {
        charge(span);
        if (const auto* prior = lookup(frame, stmt.name)) {
            if (prior->frozen) fail(span, "cannot reassign " + stmt.name);
            check_type(item.type, prior->value.type, span);
        }
        frame.locals.insert_or_assign(stmt.name, Binding{std::move(item)});
        return block(frame, stmt.body);
    };
    Flow flow;
    if (name && name->name == "range" && !function(name->name) && !lookup(frame, name->name)) {
        const auto& args = range->arguments;
        if (args.empty() || args.size() > 3) fail(span, "range requires one to three arguments");
        AstNamedType type{"i64", span};
        for (auto id : args) {
            const auto h = hint(frame, id);
            if (!h.empty()) { type.name = h; break; }
        }
        if (!integer(type.name)) fail(span, "range requires integer arguments");
        auto number = [&](AstExprId id) { return eval(frame, id, type).scalar_value(span); };
        auto current = args.size() > 1 ? number(args[0]) : Scalar{type.name, 0};
        const auto limit = number(args[args.size() > 1 ? 1 : 0]);
        const auto step = args.size() == 3 ? number(args[2]) : Scalar{type.name, 1};
        if (!step.bits) fail(span, "range step must not be zero");
        const auto compare = negative(step) ? BinaryOp::Greater : BinaryOp::Less;
        static const TypeStore types;
        const auto id = types.named_integer(type.name).value();
        while (binary(compare, current, limit, span).bits) {
            flow = iteration(scalar_value(current, span));
            if (flow.exit == Exit::Break || flow.exit == Exit::Return) break;
            // A step beyond the type's range has already crossed stop.
            if (taipan_integer_calculate(TAIPAN_INT_ADD, current.bits, step.bits,
                types.integer_width(id), types.integer_signed(id), &current.bits)) break;
        }
    } else {
        auto sequence = eval(frame, stmt.iterable);
        if (sequence.type.name != "Array") fail(span, "for requires range or Array");
        for (auto& item : sequence.fields) {
            flow = iteration(std::move(item));
            if (flow.exit == Exit::Break || flow.exit == Exit::Return) break;
        }
    }
    if (!existing) frame.locals.erase(stmt.name);
    if (flow.exit == Exit::Return) return flow;
    return flow.exit == Exit::Break ? Flow{} : block(frame, stmt.otherwise);
}

Flow Evaluator::execute(Frame& frame, const AstStmt& stmt) {
    const auto& node = stmt.kind;
    const auto span = stmt.span;
    if (auto* var = std::get_if<AstVariableStmt>(&node)) declare(frame, *var, span);
    else if (auto* set = std::get_if<AstAssignStmt>(&node)) {
        auto it = frame.locals.find(set->name);
        if (it == frame.locals.end() || it->second.frozen) fail(span, "cannot reassign " + set->name);
        it->second.value = eval(frame, set->value, it->second.value.type);
    } else if (auto* set = std::get_if<AstFieldAssignStmt>(&node)) {
        auto& target = destination(frame, set->target);
        target = eval(frame, set->value, target.type);
    } else if (auto* expr = std::get_if<AstExprStmt>(&node)) {
        (void)eval(frame, expr->value);
    } else if (auto* result = std::get_if<AstReturnStmt>(&node)) {
        if (result->value) return {Exit::Return, eval(frame, *result->value, frame.result)};
        if (frame.result.name != "None") fail(span, "missing return value");
        return {Exit::Return};
    } else if (auto* branch = std::get_if<AstIfStmt>(&node)) {
        return block(frame, eval(frame, branch->condition, {"bool", span}).bits ? branch->yes : branch->no);
    } else if (auto* loop_stmt = std::get_if<AstWhileStmt>(&node)) {
        while (eval(frame, loop_stmt->condition, {"bool", span}).bits) {
            auto flow = block(frame, loop_stmt->body);
            if (flow.exit == Exit::Break) return {};
            if (flow.exit == Exit::Return) return flow;
        }
        return block(frame, loop_stmt->otherwise);
    } else if (auto* for_stmt = std::get_if<AstForStmt>(&node)) return loop(frame, *for_stmt, span);
    else if (std::holds_alternative<AstContinueStmt>(node)) return {Exit::Continue};
    else if (std::holds_alternative<AstBreakStmt>(node)) return {Exit::Break};
    else if (auto* ct = std::get_if<AstComptimeStmt>(&node)) {
        if (block(frame, ct->body).exit != Exit::Next) fail(span, "control flow cannot leave a comptime block");
    } else fail(span, "unsafe, suspension and unsupported statements cannot execute at compile time");
    return {};
}

Flow Evaluator::block(Frame& frame, const std::vector<AstStmtId>& body, bool scoped) {
    std::vector<std::string> introduced;
    Flow flow;
    for (auto id : body) {
        const auto& stmt = ast.stmt(id);
        charge(stmt.span);
        flow = execute(frame, stmt);
        if (flow.exit != Exit::Next) break;
        if (scoped) if (auto* var = std::get_if<AstVariableStmt>(&stmt.kind)) introduced.push_back(var->name);
    }
    for (auto& name : introduced) frame.locals.erase(name);
    return flow;
}

void Evaluator::load_globals() {
    if (ast.comptime.empty()) return;
    Frame frame;
    for (auto id : ast.comptime) {
        const auto& stmt = ast.stmt(id);
        if (auto* var = std::get_if<AstVariableStmt>(&stmt.kind)) {
            if (function(var->name) || structure(var->name)) fail(stmt.span, "duplicate declaration " + var->name);
            declare(frame, *var, stmt.span);
            globals.insert(frame.locals.extract(var->name));
        } else (void)execute(frame, stmt);
    }
}
} // namespace taipan::ct
