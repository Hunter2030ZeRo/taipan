#include "comptime_eval.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/support/utf8.h"
#include <algorithm>

namespace taipan::ct {
Value Evaluator::call(Frame& frame, const AstCallExpr& call, Span span, const AstNamedType& expected) {
    const auto& kind = ast.expr(call.callee).kind;
    if (auto* member = std::get_if<AstMemberExpr>(&kind)) {
        if (auto value = enum_value(frame, *member, &call, span, expected)) return std::move(*value);
        return member_call(frame, *member, call, span);
    }
    const auto* apply = std::get_if<AstTypeApplyExpr>(&kind);
    const auto* callee = std::get_if<AstNameExpr>(apply ? &ast.expr(apply->object).kind : &kind);
    if (!callee || lookup(frame, callee->name)) fail(span, "expected a direct call to a Taipan function");
    const auto& name = callee->name;
    const auto& args = call.arguments;
    if (name == alloc::box.symbol) {
        if (!apply || args.size() != 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
            fail(span, "Box[T](value) requires one positional argument");
        const auto type = resolve(frame, {name, span, apply->arguments});
        validate_value_type(frame, type);
        Value box{type};
        box.fields.push_back(eval(frame, args.front(), type.arguments.front()));
        return box;
    }
    if (name == "Buffer") {
        if (apply || args.size() != 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
            fail(span, "Buffer requires one positional size argument");
        const auto size = eval(frame, args.front(), {"i64", span}).bits;
        if (size > INT64_MAX) fail(span, "Buffer size must not be negative");
        charge(span, size);
        return {{"Buffer", span}, 0, {}, std::string(size, '\0')};
    }
    if (sequence_storage(name) && apply) {
        const auto type = resolve(frame, {name, span, apply->arguments});
        validate_value_type(frame, type);
        if (name == alloc::storage.symbol) {
            if (args.size() > 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
                fail(span, "Storage[T]() takes an optional positional capacity");
            Value result{type};
            if (!args.empty()) result.capacity = eval(frame, args.front(), {"i64", span}).bits;
            if (result.capacity > INT64_MAX) fail(span, "Storage capacity cannot be negative");
            charge(span, result.capacity);
            return result;
        }
        if (!args.empty()) fail(span, "Vec[T]() takes no arguments");
        return {type};
    }
    if (auto* s = structure(name)) return construct(frame, *s, call, span, apply, expected);
    const auto* target = function(name);
    for (std::size_t i = 0; i < call.argument_names.size(); ++i) {
        const auto& label = call.argument_names[i];
        if (label.empty() || (!target && name == "sum" && i == 1 && label == "start")) continue;
        fail(span, "named arguments require a struct constructor or sum start");
    }
    if (target) {
        if (target->parameters.size() != args.size()) fail(span, "incorrect argument count for " + name);
        Frame nested;
        if (apply && target->generics.size() != apply->arguments.size())
            fail(span, "provide all generic arguments when evaluating " + name);
        for (const auto& p : target->generics) {
            if (p.comptime && (!p.bound || !comptime_scalar(*p.bound)))
                fail(p.span, "comptime parameter requires an integer, bool or char type");
        }
        try {
            AstNamedType instance{name, span};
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
                instance.arguments.push_back(concrete);
                if (p.comptime) nested.locals.emplace(p.name, Binding{parameter(concrete), true});
                else validate_value_type(nested, concrete);
            }
            if (std::ranges::any_of(target->generics, [](const auto& p) { return !p.comptime && p.bound; }))
                checks.comptime_calls.try_emplace(GenericContext::spelling(instance), instance);
            return invoke(frame, nested, *target, call, span, std::move(evaluated));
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
    if (name == "abs" || name == "min" || name == "max" || name == "sum" || name == "all" || name == "any")
        return numeric_builtin(frame, name, args, expected, span);
    return builtin(frame, name, args, span);
}

Value Evaluator::invoke(Frame& frame, Frame& nested, const AstFunction& target, const AstCallExpr& call,
                        Span span, std::vector<std::optional<Value>> evaluated) {
    const auto offset = target.owner && !target.parameters.empty() && target.parameters.front().name == "self" ? 1u : 0u;
    const auto& args = call.arguments;
    if (target.foreign) fail(span, "FFI call to " + target.name + " is forbidden");
    if (target.parameters.size() != args.size() + offset) fail(span, "incorrect argument count for " + target.name);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& p = target.parameters[i + offset];
        const auto type = resolve(nested, p.type);
        if (!evaluated.empty() && evaluated[i]) {
            check_type(evaluated[i]->type, type, span);
            nested.locals.emplace(p.name, Binding{std::move(*evaluated[i])});
        } else nested.locals.emplace(p.name, Binding{eval(frame, args[i], type)});
    }
    nested.borrowed_storage = frame.borrowed_storage;
    std::vector<std::pair<Place, Binding*>> inputs;
    std::set<std::uint64_t> seen;
    for (std::size_t i = 0; i < args.size(); ++i) {
        auto& arg = nested.locals.at(target.parameters[i + offset].name);
        validate_storage(arg.value, span);
        // Method arguments can originate in a different expression arena.
        // Only named caller storage has a stable path for mutation.
        const auto origin = target.owner ? std::nullopt : destination(frame, args[i], false);
        if (!origin || origin->root->frozen) {
            nested.borrow(arg.value);
            continue;
        }
        nested.borrow_shared(arg.value, seen);
        inputs.emplace_back(*origin, &arg);
    }
    auto result = run_body(nested, target, span);
    for (auto& [place, arg] : inputs)
        if (arg->written) write_back(frame, place, arg->value, span);
    return result;
}

Value Evaluator::run_body(Frame& nested, const AstFunction& target, Span span) {
    nested.result = resolve(nested, target.return_type);
    Flow flow;
    try {
        flow = block(nested, target.body, false);
    } catch (Propagate& failure) {
        return std::move(failure.error);
    }
    if (flow.exit != Exit::Return && (flow.exit != Exit::Next || nested.result.name != "None"))
        fail(span, "function did not return a value");
    return std::move(flow.value);
}

Value Evaluator::numeric_builtin(Frame& frame, const std::string& name, const std::vector<AstExprId>& args,
                                 const AstNamedType& expected, Span span) {
    const bool sum = name == "sum";
    const bool logical = name == "all" || name == "any";
    if (args.empty() || ((name == "abs" || logical) && args.size() != 1) || (sum && args.size() > 2))
        fail(span, "incorrect argument count for " + name);
    auto numeric = [](const auto& type) { return integer(type) || floating(type); };
    std::vector<Value> items;
    AstNamedType type{"auto", span};
    std::uint64_t revision{};
    if (sum || (name != "abs" && args.size() == 1)) {
        const auto& source = ast.expr(args[0]);
        const auto* literal = std::get_if<AstArrayExpr>(&source.kind);
        if (literal && literal->elements.empty() && !source.constant_type) {
            if (logical) return scalar_value({"bool", name == "all"}, span);
            if (!sum) fail(span, name + " requires a non-empty sequence");
            type.name = args.size() == 2 ? hint(frame, args[1]) : expected.name;
            if (type.name.empty() || type.name == "auto")
                type.name = args.size() == 2 && float_literal(args[1]) ? "f64" : "i64";
        } else {
            auto sequence = eval(frame, args[0], {"auto", span}, Read::Projection);
            if (sequence.type.name != "Array" && !sequence_storage(sequence.type.name) && sequence.type.name != "Slice")
                fail(span, name + " requires an Array, Slice or Vec");
            if (sequence.type.name != "Array") revision = sequence.bits;
            type = sequence.type.arguments.front();
            items = std::move(sequence.fields);
        }
    } else {
        for (auto arg : args) {
            const auto known = hint(frame, arg);
            if (!known.empty()) { type.name = known; break; }
        }
        if (type.name == "auto") {
            if (numeric(expected.name)) type = expected;
            else if (std::ranges::any_of(args, [&](auto arg) { return float_literal(arg); })) type.name = "f64";
        }
        for (auto arg : args) {
            items.push_back(eval(frame, arg, type));
            type = items.back().type;
        }
    }
    if (logical) {
        if (!scalar(type.name)) fail(span, "all/any require numeric, bool or char elements");
        const bool all = name == "all";
        for (const auto& item : items) {
            charge(span);
            const bool truth = convert(item.scalar_value(span), "bool", span).bits;
            if (truth != all) return scalar_value({"bool", truth}, span);
        }
        return scalar_value({"bool", all}, span);
    }
    if (!numeric(type.name) && !(type.name == "char" && (name == "min" || name == "max")))
        fail(span, "invalid numeric argument for " + name);
    if (items.empty() && !sum) fail(span, name + " requires a non-empty sequence");
    if (name == "abs") {
        auto input = items.front().scalar_value(span);
        return scalar_value(negative(input) ? negate(input, span) : input, span);
    }
    Scalar result{type.name, 0};
    if (sum && args.size() == 2) {
        result = eval(frame, args[1], type).scalar_value(span);
        if (revision && state.invalid_storage.contains(revision))
            fail(span, "sum start mutates the input Vec or slice");
    }
    if (!sum) result = items.front().scalar_value(span);
    for (std::size_t i = sum ? 0 : 1; i < items.size(); ++i) {
        charge(span);
        auto value = items[i].scalar_value(span);
        if (sum) result = binary(BinaryOp::Add, result, value, span);
        else if (binary(name == "min" ? BinaryOp::Less : BinaryOp::Greater, value, result, span).bits) result = value;
    }
    return scalar_value(result, span);
}

Value Evaluator::builtin(Frame& frame, const std::string& name, const std::vector<AstExprId>& args, Span span) {
    if (name == "assert" && args.size() == 1) {
        if (!eval(frame, args.front(), {"bool", span}).bits) fail(span, "assertion failed");
        return {{"", span}};
    }
    if ((name == "len" || name == "bool") && args.size() == 1) {
        if (const auto* source = named_sequence(frame, args.front())) {
            const auto n = source->type.name == "Buffer" ? source->text.size() : source->fields.size();
            return scalar_value(name == "len" ? Scalar{"i64", n} : Scalar{"bool", n != 0}, span);
        }
    }
    if (name == "len" && args.size() == 1) {
        auto value = eval(frame, args.front());
        if (structure(value.type.name)) {
            require_protocol(value, "Sized", span);
            return dispatch(frame, value, "length", {{}, {}}, span);
        }
        if (value.type.name == "str") return scalar_value({"i64", text_length(value, span)}, span);
        if (value.type.name == "Buffer") return scalar_value({"i64", value.text.size()}, span);
        if (value.type.name != "Array" && !sequence_storage(value.type.name) && value.type.name != "Slice")
            fail(span, "len requires an Array, Vec, Slice, Buffer or str");
        return scalar_value({"i64", value.fields.size()}, span);
    }
    if (args.empty()) {
        if (name == "str") return text_value({}, span);
        if (name == "bool" || name == "int" || name == "float")
            return scalar_value({name == "bool" ? "bool" : name == "int" ? "i64" : "f64", 0}, span);
    }
    const bool conversion = scalar(name) || name == "int" || name == "float" || name == "str"
                            || name == "ord" || name == "chr";
    if ((conversion && args.size() == 1) || (name == "int" && args.size() == 2)) {
        const auto& first = ast.expr(args.front());
        if (integer(name) && !first.constant_type)
            if (auto* n = std::get_if<AstIntegerExpr>(&first.kind))
                return scalar_value(literal(n->text, name, span), span);
        if (std::holds_alternative<AstNoneExpr>(first.kind)) {
            if (name == "bool") return scalar_value({"bool", 0}, span);
            if (name == "str") return text_value("None", span);
        }
        auto value = eval(frame, args.front());
        if (args.size() == 2 && value.type.name != "str") fail(span, "int with explicit base requires a str");
        if (value.type.name == "str") {
            if (name == "str") return value;
            if (name == "bool") return scalar_value({"bool", !value.text.empty()}, span);
            if (name == "float") return scalar_value(parse_float(value.text, span), span);
            if (name == "int") {
                std::int64_t base = 10;
                if (args.size() == 2) {
                    const auto b = eval(frame, args[1]).scalar_value(span);
                    if (!integer(b.type) || negative(b) || b.bits == 1 || b.bits > 36)
                        fail(span, "int base must be 0 or between 2 and 36");
                    base = static_cast<std::int64_t>(b.bits);
                }
                return scalar_value(parse_int(value.text, base, span), span);
            }
            if (name == "char" || name == "ord") {
                std::size_t offset = 0;
                std::uint32_t point;
                if (!taipan_utf8_next(value.text.data(), value.text.size(), &offset, &point) || offset != value.text.size())
                    fail(span, name + " requires exactly one Unicode scalar");
                return scalar_value({name == "ord" ? "i64" : "char", point}, span);
            }
            fail(span, "invalid conversion from str to " + name);
        }
        if (value.type.name == "None") {
            if (name == "str") return text_value("None", span);
            if (name == "bool") return scalar_value({"bool", 0}, span);
        }
        if (name == "bool" && value.type.name == "Buffer") return scalar_value({"bool", !value.text.empty()}, span);
        if (name == "bool" && (value.type.name == "Array" || sequence_storage(value.type.name) || value.type.name == "Slice"))
            return scalar_value({"bool", !value.fields.empty()}, span);
        auto input = value.scalar_value(span);
        if (name == "ord") {
            if (input.type != "char") fail(span, "ord requires a char or one-scalar str");
            return scalar_value({"i64", input.bits}, span);
        }
        if (name == "chr" || (name == "str" && input.type == "char")) {
            if (name == "chr" && !integer(input.type)) fail(span, "chr requires an integer");
            const auto point = convert(input, "char", span);
            char bytes[4];
            const auto size = taipan_utf8_encode(static_cast<std::uint32_t>(point.bits), bytes);
            return text_value(std::string(bytes, size), span);
        }
        if (name == "str") return text_value(spelling(input), span);
        return scalar_value(convert(input, name, span), span);
    }
    fail(span, "runtime or unsupported call to '" + name + "' is forbidden");
}

const AstFunction* Evaluator::method(const AstStruct& owner, const std::string& name) const {
    const auto& source = ast.generic_source() ? *ast.generic_source() : ast;
    for (auto id : owner.methods) {
        const auto& fn = source.function(id);
        if (fn.name == name) return &fn;
    }
    return nullptr;
}

Value Evaluator::member_call(Frame& frame, const AstMemberExpr& member, const AstCallExpr& call, Span span) {
    // Associated functions have a type on the left. An instance is evaluated
    // once, before arguments, with an optional path for receiver write-back.
    const auto& object = ast.expr(member.object);
    const auto* applied = std::get_if<AstTypeApplyExpr>(&object.kind);
    const auto* name = std::get_if<AstNameExpr>(applied ? &ast.expr(applied->object).kind : &object.kind);
    const bool associated = name && !lookup(frame, name->name)
        && (structure(name->name) || frame.parameters.contains(name->name));
    AstNamedType owner{"", object.span};
    if (associated) {
        owner = {name->name, object.span};
        if (applied) owner.arguments = applied->arguments;
        owner = resolve(frame, std::move(owner));
    } else {
        const auto receiver_type = hint(frame, member.object);
        if (receiver_type == "Vec") return standard_method(frame, member, call, span);
        if (receiver_type == alloc::storage.symbol) return storage_method(frame, member, call, span);
        if (receiver_type == "Buffer") return buffer_method(frame, member, call, span);
        auto receiver = eval(frame, member.object);
        if (receiver.type.name == "str") return text_method(frame, receiver, member.name, call, span);
        return dispatch(frame, receiver, member.name, call, span, destination(frame, member.object, false));
    }
    Value type{owner};
    return dispatch(frame, type, member.name, call, span, {}, {}, true);
}

Value Evaluator::dispatch(Frame& frame, Value& object, const std::string& name, const AstCallExpr& call,
                          Span span, std::optional<Place> place, std::vector<std::optional<Value>> args, bool associated) {
    const auto owner = object.type;
    Frame nested;
    for (const auto& label : call.argument_names)
        if (!label.empty()) fail(span, "methods require positional arguments");
    const auto* record = structure(owner.name);
    const auto* fn = record ? method(*record, name) : nullptr;
    if (!fn) fail(span, "unknown method " + owner.name + "." + name);
    if (fn->foreign || !fn->generics.empty()) fail(span, "method requires a concrete Taipan definition");
    const bool receiver = !fn->parameters.empty() && fn->parameters.front().name == "self";
    if (associated == receiver) fail(span, "instance methods require a value; associated functions require the struct name");
    if (record->generics.size() != owner.arguments.size()) fail(span, "incorrect generic arguments for " + owner.name);
    if (associated) validate_value_type(frame, owner);
    nested.parameters.emplace("Self", owner);
    for (std::size_t i = 0; i < owner.arguments.size(); ++i) {
        const auto& p = record->generics[i];
        const auto& arg = owner.arguments[i];
        nested.parameters.emplace(p.name, arg);
        if (p.comptime) nested.locals.emplace(p.name, Binding{parameter(arg), true});
    }
    if (receiver) nested.locals.emplace("self", Binding{std::move(object)});
    try {
        if (place) frame.receivers.push_back(*place);
        auto result = invoke(frame, nested, *fn, call, span, std::move(args));
        if (place) {
            place = std::move(frame.receivers.back());
            frame.receivers.pop_back();
        }
        if (receiver && nested.locals.at("self").written) {
            if (!place) fail(span, "mutating method requires a mutable local or parameter receiver");
            if (place->conflict) fail(span, "overlapping receiver mutation during argument evaluation");
            assign(frame, *place, std::move(nested.locals.at("self").value), span);
        } else if (receiver) object = std::move(nested.locals.at("self").value);
        return result;
    } catch (const DiagnosticError& error) {
        throw DiagnosticError(error.kind, std::string(error.what()) + "\n  while evaluating " + owner.name + "." + name, error.span);
    }
}
} // namespace taipan::ct
