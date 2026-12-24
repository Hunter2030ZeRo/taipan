#include "comptime_eval.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/prelude.hpp"
#include "taipan/semantic/types.hpp"
#include "taipan/support/array.h"
#include <algorithm>

namespace taipan::ct {
void check_type(const AstNamedType& type, const AstNamedType& expected, Span span) {
    if (expected.name == "auto" && !expected.pointers && expected.arguments.empty()) return;
    if (GenericContext::spelling(expected) != GenericContext::spelling(type))
        fail(span, "expected " + GenericContext::spelling(expected) + ", got " + GenericContext::spelling(type));
}

namespace {
std::size_t weight(const Value& value) {
    std::size_t size = 1 + value.text.size();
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
    if (type.pointers || !type.arguments.empty() || !scalar(type.name)) fail(span, "expected a number, bool or char");
    return {type.name, bits};
}

void Evaluator::charge(Span span, std::size_t cost) {
    if (cost > state.remaining) fail(span, "evaluation step or value size limit exceeded");
    state.remaining -= cost;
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
    if (type.name == "Optional" && type.arguments.size() == 1 && !type.pointers &&
        (type.arguments.front().name == "Optional" || type.arguments.front().name == "None"))
        return type.arguments.front();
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
    if (value.type.name != "Array" && !sequence_storage(value.type.name) && value.type.name != "Slice")
        fail(span, "indexing requires an Array, Vec or Slice");
    const auto length = value.fields.size();
    const auto input = eval(frame, key).scalar_value(span);
    static const TypeStore types;
    const auto type = types.named_integer(input.type);
    std::uint64_t result{};
    if (!type || !taipan_array_index(input.bits, types.integer_width(*type), types.integer_signed(*type), length, &result))
        fail(span, "invalid array index or index out of bounds");
    return result;
}

bool Evaluator::float_literal(AstExprId id) const {
    const auto& kind = ast.expr(id).kind;
    if (std::holds_alternative<AstFloatExpr>(kind)) return true;
    if (auto* op = std::get_if<AstNegateExpr>(&kind)) return float_literal(op->operand);
    if (auto* op = std::get_if<AstBinaryExpr>(&kind)) return float_literal(op->lhs) || float_literal(op->rhs);
    return false;
}

// Contextual literals adopt the type of their typed peer, including a
// function's declared result, without evaluating that operand twice.
AstNamedType Evaluator::type_hint(const Frame& frame, AstExprId id) const {
    const auto& expr = ast.expr(id);
    if (expr.constant_type) return *expr.constant_type;
    auto named = [&](std::string name) { return AstNamedType{std::move(name), expr.span}; };
    if (std::holds_alternative<AstStringExpr>(expr.kind)) return named("str");
    if (std::holds_alternative<AstNoneExpr>(expr.kind)) return named("None");
    if (std::holds_alternative<AstIsNoneExpr>(expr.kind)) return named("bool");
    if (const auto* load = std::get_if<AstDereferenceExpr>(&expr.kind)) {
        const auto source = type_hint(frame, load->operand);
        if (source.name == alloc::box.symbol && source.arguments.size() == 1) return source.arguments.front();
    }
    if (const auto* slice = std::get_if<AstSliceExpr>(&expr.kind)) {
        const auto owner = type_hint(frame, slice->object);
        if (owner.name == "Buffer") return AstNamedType{"Slice", expr.span, {named("u8")}};
        if (sequence_storage(owner.name) || owner.name == "Slice") return AstNamedType{"Slice", expr.span, owner.arguments};
        return named("str");
    }
    if (const auto* propagation = std::get_if<AstPropagateExpr>(&expr.kind)) {
        const auto result = type_hint(frame, propagation->operand);
        if (result.name == "Result" && result.arguments.size() == 2) return result.arguments.front();
    }
    if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
        if (auto* binding = lookup(frame, name->name)) {
            const auto& v = binding->value;
            if (binding->narrowed && v.type.name == "Optional")
                return v.bits ? v.type.arguments.front() : named("None");
            return v.type;
        }
        if (auto it = frame.parameters.find(name->name); it != frame.parameters.end()) return it->second;
        if (structure(name->name) || enumeration(name->name) || storage(name->name)) return named(name->name);
    }
    if (const auto* applied = std::get_if<AstTypeApplyExpr>(&expr.kind)) {
        auto type = type_hint(frame, applied->object);
        type.arguments = applied->arguments;
        for (auto& arg : type.arguments) arg = GenericContext::substitute(std::move(arg), frame.parameters);
        return type;
    }
    if (auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
        const auto owner = type_hint(frame, member->object);
        if (owner.name == "str") {
            const auto& name = member->name;
            if (name == "split" || name == "rsplit" || name == "splitlines")
                return AstNamedType{"Vec", expr.span, {named("str")}};
            if (name == "count" || name == "find" || name == "rfind") return named("i64");
            if (name.starts_with("is") || name == "startswith" || name == "endswith") return named("bool");
            return named("str");
        }
        if (sequence_storage(owner.name) && owner.arguments.size() == 1) {
            if (member->name == "pop" || member->name == "take" || member->name == "get") return owner.arguments.front();
            if (member->name == "capacity" || member->name == "length") return named("i64");
            if (member->name == "view") return AstNamedType{"Slice", expr.span, owner.arguments};
        }
        if (owner.name == "Buffer" && member->name == "read") return named("u32");
        if (owner.name == "Buffer" && member->name == "length") return named("i64");
        if (enumeration(owner.name)) return owner;
        if (const auto* s = structure(owner.name)) {
            const auto contextual = [&](auto&& self, AstNamedType type) -> AstNamedType {
                if (type.name == "Self") return owner;
                for (std::size_t i = 0; i < s->generics.size(); ++i)
                    if (s->generics[i].name == type.name)
                        return i < owner.arguments.size() ? owner.arguments[i] : named("");
                for (auto& arg : type.arguments) arg = self(self, std::move(arg));
                return type;
            };
            for (const auto& f : s->fields) if (f.name == member->name) return contextual(contextual, f.type);
            if (const auto* fn = method(*s, member->name)) return contextual(contextual, fn->return_type);
        }
    }
    if (auto* call = std::get_if<AstCallExpr>(&expr.kind)) {
        const auto& kind = ast.expr(call->callee).kind;
        if (std::holds_alternative<AstMemberExpr>(kind)) return type_hint(frame, call->callee);
        const auto* applied = std::get_if<AstTypeApplyExpr>(&kind);
        if (auto* name = std::get_if<AstNameExpr>(applied ? &ast.expr(applied->object).kind : &kind)) {
            if (name->name == "core.mem::size_of" || name->name == "core.mem::align_of") return named("usize");
            if (auto* f = function(name->name)) {
                if (f->generics.empty()) return f->return_type;
                // Substitute inside the return shape too: the peer of
                // 1 + singleton(i32(2))[0] is i32, never the formal T.
                ComptimeBindings known;
                const auto infer = [&](auto&& self, const AstNamedType& formal, const AstNamedType& actual) -> void {
                    if (actual.name.empty()) return;
                    if (std::ranges::find(f->generics, formal.name, &AstGenericParameter::name) != f->generics.end()) {
                        known.try_emplace(formal.name, actual);
                    } else if (formal.name == actual.name && formal.arguments.size() == actual.arguments.size()) {
                        for (std::size_t i = 0; i < formal.arguments.size(); ++i)
                            self(self, formal.arguments[i], actual.arguments[i]);
                    }
                };
                if (applied) {
                    const auto args = type_hint(frame, call->callee).arguments;
                    for (std::size_t i = 0; i < std::min(args.size(), f->generics.size()); ++i)
                        known.emplace(f->generics[i].name, args[i]);
                } else {
                    for (std::size_t i = 0; i < std::min(call->arguments.size(), f->parameters.size()); ++i)
                        infer(infer, f->parameters[i].type, type_hint(frame, call->arguments[i]));
                }
                for (const auto& p : f->generics) known.try_emplace(p.name, named(""));
                return GenericContext::substitute(f->return_type, known);
            }
            if (structure(name->name) || storage(name->name)) return type_hint(frame, call->callee);
            if (name->name == "all" || name->name == "any") return named("bool");
            if ((name->name == "sum" && !call->arguments.empty()) ||
                ((name->name == "min" || name->name == "max") && call->arguments.size() == 1)) {
                const auto source = type_hint(frame, call->arguments.front());
                if ((source.name == "Array" || sequence_storage(source.name) || source.name == "Slice") && source.arguments.size() == 1)
                    return source.arguments.front();
            }
            if (scalar(name->name)) return named(name->name);
            if (name->name == "float") return named("f64");
            if (name->name == "str" || name->name == "chr") return named("str");
            if (name->name == "len" || name->name == "int" || name->name == "ord") return named("i64");
        }
    }
    if (auto* index = std::get_if<AstIndexExpr>(&expr.kind)) {
        const auto owner = type_hint(frame, index->object);
        if (owner.name == "str") return owner;
        if (const auto* record = structure(owner.name); record && record->generics.size() == owner.arguments.size()) {
            if (const auto* get = method(*record, "get")) {
                ComptimeBindings bindings{{"Self", owner}};
                for (std::size_t i = 0; i < owner.arguments.size(); ++i)
                    bindings.emplace(record->generics[i].name, owner.arguments[i]);
                return GenericContext::substitute(get->return_type, bindings);
            }
        }
        if ((owner.name == "Array" || sequence_storage(owner.name) || owner.name == "Slice") && owner.arguments.size() == 1)
            return owner.arguments.front();
    }
    if (auto* op = std::get_if<AstBinaryExpr>(&expr.kind)) {
        if (is_comparison(op->op) || op->op == BinaryOp::And || op->op == BinaryOp::Or) return named("bool");
        const auto left = hint(frame, op->lhs);
        if (op->op == BinaryOp::ShiftLeft || op->op == BinaryOp::ShiftRight) return named(left);
        const auto right = hint(frame, op->rhs);
        if (left == "str" || right == "str") return named("str");
        const auto& type = left.empty() ? right : left;
        if (op->op == BinaryOp::Divide && (integer(type) || (type.empty() && !float_literal(id)))) return named("f64");
        return named(type);
    }
    if (auto* op = std::get_if<AstNegateExpr>(&expr.kind)) return type_hint(frame, op->operand);
    if (auto* op = std::get_if<AstBitNotExpr>(&expr.kind)) return type_hint(frame, op->operand);
    return named("");
}

Value Evaluator::eval(Frame& frame, AstExprId id, AstNamedType expected, Read read) {
    const auto& expr = ast.expr(id);
    Depth depth(state.depth, expr.span);
    charge(expr.span);
    const bool optional = expected.name == "Optional" && expected.arguments.size() == 1 && !expected.pointers;
    auto value = evaluate(frame, expr, expr.constant_type.value_or(optional ? expected.arguments.front() : expected), read);
    if (optional && value.type.name != "Optional") {
        validate_value_type(frame, expected);
        if (value.type.name == "None") return {expected};
        check_type(value.type, expected.arguments.front(), expr.span);
        Value present{expected, 1};
        present.fields.push_back(std::move(value));
        return present;
    }
    if (storage(value.type.name) || value.type.name == "Slice") {
        if (!value.bits) value.bits = state.next_storage++;
        if (sequence_storage(value.type.name)) value.capacity = std::max<std::uint64_t>(value.capacity, value.fields.size());
    }
    if (read != Read::Projection || storage(value.type.name) || value.type.name == "Slice")
        validate_storage(value, expr.span);
    check_type(value.type, expected, expr.span);
    return value;
}

Value Evaluator::evaluate(Frame& frame, const AstExpr& expr, const AstNamedType& expected, Read access) {
    const auto span = expr.span;
    const auto& node = expr.kind;
    auto wrap = [&](Scalar s) { return scalar_value(std::move(s), span); };
    if (std::holds_alternative<AstNoneExpr>(node)) return {{"None", span}};
    if (const auto* test = std::get_if<AstIsNoneExpr>(&node)) {
        const auto value = eval(frame, test->operand);
        const bool none = value.type.name == "None" || (value.type.name == "Optional" && !value.bits);
        return wrap({"bool", none != test->negated});
    }
    if (const auto* propagation = std::get_if<AstPropagateExpr>(&node)) {
        auto input = eval(frame, propagation->operand);
        // The prelude's Result has no source span. A user-defined enum
        // named Result does not participate in automatic propagation.
        const auto* result = enumeration("Result");
        if (!result || result->span.end || frame.result.name != "Result" || frame.result.arguments.size() != 2 ||
            input.type.name != "Result" || input.type.arguments.size() != 2 || input.fields.size() != 1)
            fail(span, "try requires a Result operand and a function returning Result");
        check_type(input.type.arguments[1], frame.result.arguments[1], span);
        if (!input.bits) return std::move(input.fields.front());
        input.type = frame.result;
        throw Propagate{std::move(input)};
    }
    if (const auto* n = std::get_if<AstIntegerExpr>(&node))
        return wrap(literal(n->text, integer(expected.name) || floating(expected.name) ? expected.name : "i64", span));
    if (const auto* n = std::get_if<AstFloatExpr>(&node))
        return wrap(literal(n->text, floating(expected.name) ? expected.name : "f64", span));
    if (const auto* text = std::get_if<AstStringExpr>(&node)) {
        charge(span, text->value.size());
        if (expr.constant_type && expected.name == "Buffer") return {expected, 0, {}, text->value};
        return text_value(text->value, span);
    }
    if (const auto* load = std::get_if<AstDereferenceExpr>(&node)) {
        auto box = eval(frame, load->operand);
        if (box.type.name != alloc::box.symbol) fail(span, "comptime dereference requires a Box");
        return std::move(box.fields.front());
    }
    if (const auto* b = std::get_if<AstBoolExpr>(&node)) return wrap({"bool", b->value});
    if (const auto* c = std::get_if<AstCharExpr>(&node)) return wrap({"char", c->value});
    if (const auto* name = std::get_if<AstNameExpr>(&node)) {
        const auto* local = lookup(frame, name->name);
        if (!local) fail(span, "unknown or runtime-dependent value '" + name->name + "'");
        charge(span, weight(local->value));
        if (local->narrowed && local->value.type.name == "Optional")
            return local->value.bits ? local->value.fields.front() : Value{{"None", span}};
        auto value = local->value;
        if (local->frozen) detach(value);
        return value;
    }
    if (const auto* op = std::get_if<AstBinaryExpr>(&node)) {
        if (op->op == BinaryOp::And || op->op == BinaryOp::Or) {
            auto left = eval(frame, op->lhs, {"bool", span});
            if (bool(left.bits) == (op->op == BinaryOp::Or)) return left;
            narrow(frame, op->lhs, left.bits);
            return eval(frame, op->rhs, {"bool", span});
        }
        const bool shift = op->op == BinaryOp::ShiftLeft || op->op == BinaryOp::ShiftRight;
        auto type = hint(frame, op->lhs);
        const auto right = shift ? "" : hint(frame, op->rhs);
        if (type == "str" || right == "str") {
            const auto lhs = eval(frame, op->lhs);
            return text_binary(op->op, lhs, eval(frame, op->rhs), span);
        }
        if (type.empty()) type = right;
        if (type.empty()) {
            const bool real = float_literal(op->lhs) || (!shift && float_literal(op->rhs));
            if (!is_comparison(op->op) && (op->op != BinaryOp::Divide || real)
                && (integer(expected.name) || floating(expected.name))) type = expected.name;
            else if (real) type = "f64";
        }
        const auto lhs = eval(frame, op->lhs, {type.empty() ? "auto" : type, span});
        if (lhs.type.name == "str") return text_binary(op->op, lhs, eval(frame, op->rhs), span);
        const auto rhs = eval(frame, op->rhs, {shift ? "auto" : lhs.type.name, span});
        return wrap(binary(op->op, lhs.scalar_value(span), rhs.scalar_value(span), span));
    }
    if (const auto* op = std::get_if<AstNegateExpr>(&node))
        return wrap(negate(eval(frame, op->operand, expected).scalar_value(span), span));
    if (const auto* op = std::get_if<AstBitNotExpr>(&node))
        return wrap(bit_not(eval(frame, op->operand, expected).scalar_value(span), span));
    if (const auto* op = std::get_if<AstNotExpr>(&node))
        return wrap({"bool", !eval(frame, op->operand, {"bool", span}).bits});
    if (const auto* call_expr = std::get_if<AstCallExpr>(&node)) return call(frame, *call_expr, span, expected);
    if (const auto* array = std::get_if<AstArrayExpr>(&node)) {
        if (expr.constant_type && (sequence_storage(expected.name) || expected.name == "Optional")) {
            validate_value_type(frame, expected);
            Value value{expected, expected.name == "Optional" && !array->elements.empty()};
            value.capacity = array->capacity.value_or(array->elements.size());
            for (auto field : array->elements) value.fields.push_back(eval(frame, field, expected.arguments.front()));
            return value;
        }
        AstNamedType element{"auto", span};
        if (expected.name == "Array" && expected.arguments.size() == 1) element = expected.arguments.front();
        else if (array->elements.empty()) fail(span, "empty array requires a type context");
        else for (auto item : array->elements) {
            const auto candidate = hint(frame, item);
            if (scalar(candidate)) { element.name = candidate; break; }
            if (float_literal(item)) element.name = "f64";
        }
        Value value{{"Array", span}};
        for (auto item : array->elements) {
            value.fields.push_back(eval(frame, item, element));
            element = value.fields.back().type;
        }
        value.type.arguments.push_back(element);
        value.type.array_length = value.fields.size();
        validate_value_type(frame, value.type);
        return value;
    }
    if (const auto* read = std::get_if<AstIndexExpr>(&node)) {
        auto value = eval(frame, read->object, {"auto", span}, Read::Projection);
        if (value.type.name == "str") return text_index(frame, value, read->index, span);
        if (const auto* record = structure(value.type.name)) {
            require_protocol(value, "Indexable", span);
            const auto& source = ast.generic_source() ? *ast.generic_source() : ast;
            const auto name = prelude::sequence_field(source, *record);
            if (access != Read::Projection || !name || !follows(value, "MutableIndexable"))
                return dispatch(frame, value, "get", {{}, {read->index}}, span);
            auto data = std::move(value.fields.at(field(value, *name, span)));
            validate_storage(data, span);
            value = std::move(data);
        }
        const auto slot = index(frame, value, read->index);
        if (state.invalid_storage.contains(value.bits)) fail(span, "Vec modified during indexing");
        auto item = std::move(value.fields.at(slot));
        // A row used as a value is detached. A deeper index, view or loop
        // borrows the same outer storage through the entire path.
        if (access == Read::Projection && storage(item.type.name)) item.bits = value.bits;
        else if (access == Read::Value && value.type.name != "Array") detach(item);
        return item;
    }
    if (const auto* slice = std::get_if<AstSliceExpr>(&node)) {
        auto value = eval(frame, slice->object, {"auto", span}, Read::Projection);
        if (sequence_storage(value.type.name) || value.type.name == "Slice" || value.type.name == "Buffer")
            return vector_slice(frame, std::move(value), *slice, span);
        if (value.type.name != "str") fail(span, "slicing requires str, Buffer, Vec or Slice");
        return text_slice(frame, value, *slice, span);
    }
    if (const auto* read = std::get_if<AstMemberExpr>(&node)) {
        if (auto value = enum_value(frame, *read, nullptr, span, expected)) return std::move(*value);
        auto value = eval(frame, read->object, {"auto", span}, Read::Projection);
        return std::move(value.fields.at(field(value, read->name, span)));
    }
    fail(span, "unsupported expression or runtime effect during evaluation");
}

// A closed struct can contain immutable strings even though its representation
// is not plain data for core.mem. Check its complete field graph in Semantic.
void Evaluator::validate_value_type(Frame& frame, const AstNamedType& type) {
    if (type.pointers || !type.value_type.empty() || type.value_expr)
        fail(type.span, "expected a concrete value type");
    if (type.arguments.empty() && (scalar(type.name) || type.name == "str" || type.name == "Buffer")) return;
    if (type.name == "Array") {
        (void)layout(frame, type);
        return;
    }
    if (sequence_storage(type.name) || type.name == "Slice" || type.name == alloc::box.symbol) {
        if (type.arguments.size() != 1) fail(type.span, type.name + " requires exactly one element type");
        // Resolve the entire container in Semantic, including empty vectors
        // used only in a comptime block. This shares the runtime element rules.
        checks.comptime_values.try_emplace(GenericContext::spelling(type), type);
        return;
    }
    const auto* sum = enumeration(type.name);
    if ((sum && sum->generics.size() == type.arguments.size()) || (type.name == "Optional" && type.arguments.size() == 1)) {
        checks.comptime_values.try_emplace(GenericContext::spelling(type), type);
        return;
    }
    const auto* record = structure(type.name);
    if (!record || record->generics.size() != type.arguments.size() ||
        std::ranges::any_of(record->attributes, [](const auto& attr) { return attr.name == "resource"; }))
        fail(type.span, "unsupported comptime value type " + type.name);
    checks.comptime_values.try_emplace(GenericContext::spelling(type), type);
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
        if (p.comptime != !arg.value_type.empty() || (p.comptime && (!p.bound || p.bound->name != arg.value_type)))
            fail(span, "incorrect generic argument kind for " + p.name);
        fields.parameters.emplace(p.name, arg);
        if (p.comptime) fields.locals.emplace(p.name, Binding{parameter(arg), true});
    }
    // Also validate fields which a particular call never projects, including
    // managed resources and protocol constraints on the concrete instance.
    validate_value_type(frame, value.type);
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
        for (const auto& p : target.generics) {
            if (p.name != formal.name) continue;
            if (p.comptime != !actual.value_type.empty() || (p.comptime && (!p.bound || p.bound->name != actual.value_type)))
                fail(actual.span, "incorrect generic argument kind for " + p.name);
            const auto [it, added] = bindings.emplace(p.name, actual);
            if (!added) check_type(actual, it->second, actual.span);
            return;
        }
        if (formal.name != actual.name || formal.arguments.size() != actual.arguments.size()) return;
        if (actual.name == "Array" && actual.array_length)
            infer_extent(ast, target.generics, formal, *actual.array_length, actual.span, bindings);
        for (std::size_t i = 0; i < formal.arguments.size(); ++i)
            self(self, formal.arguments[i], actual.arguments[i]);
    };
    auto inspect = [&](auto&& self, const AstNamedType& formal, AstExprId id) -> void {
        const auto& expr = ast.expr(id);
        if (auto* array = std::get_if<AstArrayExpr>(&expr.kind); array && formal.name == "Array") {
            infer_extent(ast, target.generics, formal, array->elements.size(), expr.span, bindings);
            if (formal.arguments.size() == 1 && !array->elements.empty())
                self(self, formal.arguments.front(), array->elements.front());
        } else if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
            if (auto* b = lookup(frame, name->name)) observe(observe, formal, b->value.type);
        } else if (const auto name = hint(frame, id); scalar(name) || name == "str") observe(observe, formal, {name, expr.span});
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
            if (p.name == type.name) return !bindings.contains(p.name);
        for (const auto& arg : type.arguments)
            if (self(self, arg)) return true;
        return false;
    };
    // If inferring a later argument requires evaluation, consume the prefix
    // in source order as well. A method call may update an earlier operand.
    std::size_t next = 0;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!unresolved(unresolved, target.parameters[i].type)) continue;
        for (; next <= i; ++next) {
            const auto& formal = target.parameters[next].type;
            AstNamedType context{"auto", ast.expr(args[next]).span};
            if (!unresolved(unresolved, formal)) {
                Frame inferred;
                inferred.parameters = bindings;
                for (const auto& [name, arg] : bindings)
                    if (!arg.value_type.empty()) inferred.locals.emplace(name, Binding{parameter(arg), true});
                context = resolve(inferred, formal);
            }
            evaluated[next] = eval(frame, args[next], context);
            observe(observe, formal, evaluated[next]->type);
        }
    }
}

void Evaluator::declare(Frame& frame, const AstVariableStmt& var, Span span) {
    if (lookup(frame, var.name)) fail(span, "duplicate binding " + var.name);
    auto value = eval(frame, var.initializer, resolve(frame, var.type));
    if (value.type.name.empty()) fail(span, "a binding requires a value");
    frame.mark_aliases(value);
    frame.locals.emplace(var.name, Binding{.value = std::move(value), .frozen = var.comptime});
}

Value& Place::get() const {
    auto* value = &root->value;
    for (const auto slot : fields) value = &value->fields.at(slot);
    return *value;
}

bool Place::overlaps(const Place& other) const {
    const auto common = std::min(fields.size(), other.fields.size());
    return root == other.root && std::equal(fields.begin(), fields.begin() + common, other.fields.begin());
}

std::optional<Place> Evaluator::destination(Frame& frame, AstExprId id, bool allow_index) {
    const auto& expr = ast.expr(id);
    if (auto* name = std::get_if<AstNameExpr>(&expr.kind)) {
        auto it = frame.locals.find(name->name);
        if (it != frame.locals.end()) {
            auto& binding = it->second;
            if (binding.narrowed && binding.value.type.name == "Optional" && binding.value.bits)
                return Place{&binding, {0}};
            return Place{&binding, {}};
        }
    } else if (auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
        auto place = destination(frame, member->object, allow_index);
        if (place) place->fields.push_back(field(place->get(), member->name, expr.span));
        return place;
    } else if (allow_index && std::holds_alternative<AstSliceExpr>(expr.kind)) {
        fail(expr.span, "Slice is read-only");
    } else if (auto* target = std::get_if<AstIndexExpr>(&expr.kind); target && allow_index) {
        auto place = destination(frame, target->object, true);
        if (!place) return {};
        if (const auto* record = structure(place->get().type.name)) {
            require_protocol(place->get(), "Indexable", expr.span);
            require_protocol(place->get(), "MutableIndexable", expr.span);
            const auto& source = ast.generic_source() ? *ast.generic_source() : ast;
            const auto name = prelude::sequence_field(source, *record);
            if (!name) fail(expr.span, "nested mutation requires direct get and set on the same storage field");
            place->fields.push_back(field(place->get(), *name, expr.span));
        }
        frame.receivers.push_back(*place);
        if (place->get().type.name == "Slice") fail(expr.span, "Slice is read-only");
        const auto position = index(frame, place->get(), target->index);
        if (frame.receivers.back().conflict) fail(expr.span, "overlapping mutation during indexing");
        frame.receivers.pop_back();
        place->fields.push_back(position);
        return place;
    }
    return {};
}

void Evaluator::assign(Frame& frame, const Place& place, Value value, Span span) {
    if (place.root->frozen) fail(span, "cannot modify a comptime binding");
    for (auto& active : frame.receivers)
        if (place.overlaps(active)) active.conflict = true;
    place.root->written = true;
    if (place.fields.empty()) {
        place.root->narrowed = false;
        frame.mark_aliases(value, &place.get());
    } else {
        mutate_storage(frame, place, span, false);
        auto parent = place;
        parent.fields.pop_back();
        if (sequence_storage(parent.get().type.name)) detach(value);
        else frame.mark_aliases(value, &place.get());
    }
    place.get() = std::move(value);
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
        frame.locals.insert_or_assign(stmt.name, Binding{std::move(item), false, true});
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
        auto sequence = eval(frame, stmt.iterable, {"auto", span}, Read::Projection);
        const auto outer = frame.borrowed_storage;
        frame.borrow(sequence);
        if (structure(sequence.type.name)) {
            require_protocol(sequence, "Iterable", span);
            const auto length = dispatch(frame, sequence, "length", {{}, {}}, span);
            check_type(length.type, {"i64", span}, span);
            for (std::uint64_t i = 0; length.bits <= INT64_MAX && i < length.bits; ++i) {
                auto item = dispatch(frame, sequence, "get", {{}, {stmt.iterable}}, span, {},
                                     {scalar_value({"i64", i}, span)});
                flow = iteration(std::move(item));
                if (flow.exit == Exit::Break || flow.exit == Exit::Return) break;
            }
        } else {
            if (sequence.type.name != "Array" && !sequence_storage(sequence.type.name) && sequence.type.name != "Slice")
                fail(span, "for requires range, Array, Vec or Slice");
            for (auto& item : sequence.fields) {
                detach(item);
                flow = iteration(std::move(item));
                if (flow.exit == Exit::Break || flow.exit == Exit::Return) break;
            }
        }
        frame.borrowed_storage = outer;
    }
    if (!existing) frame.locals.erase(stmt.name);
    if (flow.exit == Exit::Return) return flow;
    return flow.exit == Exit::Break ? Flow{} : block(frame, stmt.otherwise);
}

Binding* Evaluator::narrow_optional(Frame& frame, AstExprId id) {
    const auto* name = std::get_if<AstNameExpr>(&ast.expr(id).kind);
    if (!name) return nullptr;
    const auto* binding = lookup(frame, name->name);
    if (!binding || binding->value.type.name != "Optional") return nullptr;
    // Facts about a module constant apply only in this invocation.
    if (!frame.locals.contains(name->name)) {
        charge(ast.expr(id).span, weight(binding->value));
        frame.locals.emplace(name->name, *binding);
    }
    auto& local = frame.locals.at(name->name);
    local.narrowed = true;
    return &local;
}

void Evaluator::narrow(Frame& frame, AstExprId condition, bool truth) {
    const auto& node = ast.expr(condition).kind;
    if (auto* test = std::get_if<AstIsNoneExpr>(&node)) {
        narrow_optional(frame, test->operand);
    } else if (auto* negation = std::get_if<AstNotExpr>(&node)) narrow(frame, negation->operand, !truth);
    else if (const auto* op = std::get_if<AstBinaryExpr>(&node);
             op && ((truth && op->op == BinaryOp::And) || (!truth && op->op == BinaryOp::Or))) {
        narrow(frame, op->lhs, truth);
        narrow(frame, op->rhs, truth);
    }
}

Flow Evaluator::execute(Frame& frame, const AstStmt& stmt) {
    const auto& node = stmt.kind;
    const auto span = stmt.span;
    if (auto* var = std::get_if<AstVariableStmt>(&node)) declare(frame, *var, span);
    else if (auto* set = std::get_if<AstAssignStmt>(&node)) {
        auto it = frame.locals.find(set->name);
        if (it == frame.locals.end() || it->second.frozen) fail(span, "cannot reassign " + set->name);
        assign(frame, {&it->second, {}}, eval(frame, set->value, it->second.value.type), span);
    } else if (auto* set = std::get_if<AstFieldAssignStmt>(&node)) {
        if (const auto* index = std::get_if<AstIndexExpr>(&ast.expr(set->target).kind);
            index && structure(hint(frame, index->object))) {
            auto receiver = eval(frame, index->object);
            require_protocol(receiver, "MutableIndexable", span);
            (void)dispatch(frame, receiver, "set", {{}, {index->index, set->value}}, span,
                           destination(frame, index->object, false));
            return {};
        }
        const auto target = destination(frame, set->target, true);
        if (!target) fail(span, "cannot modify a temporary or comptime binding");
        frame.receivers.push_back(*target);
        auto value = eval(frame, set->value, target->get().type);
        if (frame.receivers.back().conflict) fail(span, "overlapping mutation during assignment");
        frame.receivers.pop_back();
        assign(frame, *target, std::move(value), span);
    } else if (auto* store = std::get_if<AstPointerAssignStmt>(&node)) {
        box_store(frame, *store, span);
    } else if (auto* expr = std::get_if<AstExprStmt>(&node)) {
        (void)eval(frame, expr->value);
    } else if (auto* result = std::get_if<AstReturnStmt>(&node)) {
        if (result->value) return {Exit::Return, eval(frame, *result->value, frame.result)};
        if (frame.result.name != "None") fail(span, "missing return value");
        return {Exit::Return};
    } else if (auto* stmt = std::get_if<AstMatchStmt>(&node)) {
        return match(frame, *stmt, span);
    } else if (auto* branch = std::get_if<AstIfStmt>(&node)) {
        const auto taken = eval(frame, branch->condition, {"bool", span}).bits != 0;
        narrow(frame, branch->condition, taken);
        return block(frame, taken ? branch->yes : branch->no);
    } else if (auto* loop_stmt = std::get_if<AstWhileStmt>(&node)) {
        while (eval(frame, loop_stmt->condition, {"bool", span}).bits) {
            narrow(frame, loop_stmt->condition, true);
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
