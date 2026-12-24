#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/math.hpp"
#include "taipan/semantic/hosted.hpp"
#include "statistics.hpp"
#include "taipan/semantic/bits.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/support/integer.h"
#include "taipan/support/numeric_parse.h"
#include "taipan/support/utf8.h"

namespace taipan {

std::optional<BuiltinId> find_bits_builtin(std::string_view symbol) {
    for (const auto& function : bit_functions)
        if (symbol == function.symbol) return function.builtin;
    return {};
}

std::optional<BuiltinId> find_math_builtin(std::string_view symbol) {
    for (const auto& function : math_functions)
        if (symbol == function.symbol) return function.builtin;
    return {};
}

std::optional<BuiltinId> find_statistics_builtin(std::string_view symbol) {
    for (const auto& function : statistics::functions)
        if (symbol == function.member.symbol) return function.builtin;
    return {};
}

std::optional<TypeId> Semantic::builtin_type(BuiltinId builtin, std::string_view name, const AstCallExpr& call) {
    if (const auto* fn = hosted_function(builtin)) return hosted_type(*fn, ast_.expr(call.callee).span);
    if (const auto* bits = bit_function(builtin)) {
        if (bits->counts()) return model_.types.i64();
        if (call.arguments.empty()) return {};
        return known_type(call.arguments.front());
    }
    if (is_statistic(builtin)) return model_.types.f64();
    if (const auto* math = math_function(builtin)) return math->return_type(model_.types);
    switch (builtin) {
    case BuiltinId::PtrIsNull: case BuiltinId::PtrEqual: return model_.types.boolean();
    case BuiltinId::PtrOffset:
        if (call.arguments.empty()) return {};
        return known_type(call.arguments.front());
    case BuiltinId::MemSizeOf: case BuiltinId::MemAlignOf: return model_.types.usize();
    case BuiltinId::AllocDeallocate:
    case BuiltinId::MemCopy: case BuiltinId::MemFill: return model_.types.void_type();
    case BuiltinId::TaskReadByte: return model_.types.i32();
    case BuiltinId::TaskYield:
    case BuiltinId::TaskWaitReadable: case BuiltinId::TaskWaitWritable: case BuiltinId::TaskWriteByte:
    case BuiltinId::Print: case BuiltinId::Assert: return model_.types.void_type();
    case BuiltinId::BufferCreate: return model_.types.buffer();
    case BuiltinId::Float32: return model_.types.f32();
    case BuiltinId::Float64: case BuiltinId::FloatConvert: return model_.types.f64();
    case BuiltinId::IntegerConvert: return model_.types.named_integer(name);
    case BuiltinId::IntConvert: case BuiltinId::Length: case BuiltinId::Ord: return model_.types.i64();
    case BuiltinId::CharConvert: return model_.types.character();
    case BuiltinId::StringConvert: case BuiltinId::Bin: case BuiltinId::Oct: case BuiltinId::Hex:
    case BuiltinId::StringFromChar: case BuiltinId::Chr: return model_.types.string();
    case BuiltinId::BoolConvert: case BuiltinId::All: case BuiltinId::Any: return model_.types.boolean();
    case BuiltinId::Abs:
        if (!call.arguments.empty()) {
            if (const auto known = known_type(call.arguments.front())) return known;
            if (literal_context(call.arguments.front()) == model_.types.f64()) return model_.types.f64();
        }
        return {};
    case BuiltinId::Min: case BuiltinId::Max: case BuiltinId::Sum:
        if (call.arguments.empty()) return {};
        if (const auto known = known_type(call.arguments.front())) {
            const auto& type = model_.types.get(*known);
            if (type.kind == TypeKind::Array || type.kind == TypeKind::Slice || model_.types.is_vec(*known)) return type.parameters.front();
            if (builtin != BuiltinId::Sum) return known;
        }
        for (const auto argument : call.arguments) if (const auto known = known_type(argument)) return known;
        for (const auto argument : call.arguments) if (literal_context(argument) == model_.types.f64()) return model_.types.f64();
        return {};
    default: return {};
    }
}

TypeId Semantic::builtin_expression(AstExprId id, BuiltinId builtin, std::string_view name, std::optional<TypeId> expected) {
    const auto& expr = ast_.expr(id);
    const auto& call = std::get<AstCallExpr>(expr.kind);
    auto fail = [&](const std::string& message) -> void { throw DiagnosticError(DiagnosticKind::Semantic, message, expr.span); };
    auto count = [&](std::size_t low, std::size_t high, const char* message) {
        if (call.arguments.size() < low || call.arguments.size() > high) fail(message);
    };
    auto source_type = [&](AstExprId argument) {
        auto type = known_type(argument).value_or(literal_context(argument));
        return type == model_.types.string_literal() ? model_.types.string() : type;
    };
    auto finish = [&](TypeId type, const std::vector<TypeId>& parameters, BuiltinId resolved) {
        model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type(parameters, type), {}, {}, resolved});
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        if (expected) require_type(type, *expected, expr.span);
        if (model_.types.is_integer(type)) validate_integer_constant(id);
        return type;
    };
    if (builtin == BuiltinId::AllocAllocate) fail("alloc.allocate requires an explicit element type via allocate[T]()");
    if (builtin == BuiltinId::AllocDeallocate) {
        if (!unsafe_depth_) fail("alloc.deallocate requires unsafe");
        count(1, 1, "alloc.deallocate expects one pointer");
        const auto pointer = expression(call.arguments.front());
        const auto& type = model_.types.get(pointer);
        if (type.kind != TypeKind::Pointer || !model_.types.is_plain_data(type.parameters.front()))
            fail("alloc.deallocate requires a pointer to plain data");
        check_runtime_symbols(expr.span);
        return finish(model_.types.void_type(), {pointer}, builtin);
    }
    if (builtin == BuiltinId::PtrNull) fail("core.ptr.null requires an explicit pointee type via null[T]()");
    if (builtin == BuiltinId::PtrIsNull || builtin == BuiltinId::PtrEqual || builtin == BuiltinId::PtrOffset) {
        if (!unsafe_depth_) fail("core.ptr requires unsafe");
        if (builtin == BuiltinId::PtrIsNull) count(1, 1, "core.ptr.is_null expects one pointer");
        if (builtin == BuiltinId::PtrEqual) count(2, 2, "core.ptr.equal expects two pointers of the same type");
        if (builtin == BuiltinId::PtrOffset) count(2, 2, "core.ptr.offset expects a pointer and an integer element count");
        const auto pointer = source_type(call.arguments[0]);
        if (model_.types.get(pointer).kind != TypeKind::Pointer) fail("core.ptr expects a pointer argument");
        expression(call.arguments[0], pointer);
        if (builtin == BuiltinId::PtrIsNull) return finish(model_.types.boolean(), {pointer}, builtin);
        if (builtin == BuiltinId::PtrEqual) {
            expression(call.arguments[1], pointer);
            return finish(model_.types.boolean(), {pointer, pointer}, builtin);
        }
        const auto target = model_.types.get(pointer).parameters.front();
        if (model_.types.get(target).kind == TypeKind::Opaque) fail("core.ptr.offset requires a sized pointee");
        const auto index = source_type(call.arguments[1]);
        if (!model_.types.is_integer(index)) fail("core.ptr.offset requires an integer element count");
        expression(call.arguments[1], index);
        return finish(pointer, {pointer, index}, builtin);
    }
    if (const auto* fn = hosted_function(builtin)) {
        const auto parameters = hosted_arguments(*fn, call, expr.span);
        return finish(hosted_type(*fn, expr.span), parameters, builtin);
    }
    if (builtin == BuiltinId::MemSizeOf || builtin == BuiltinId::MemAlignOf)
        fail("core.mem layout query requires a type argument");
    if (builtin == BuiltinId::MemCopy || builtin == BuiltinId::MemFill) {
        if (!unsafe_depth_) fail("core.mem copy and fill require unsafe");
        count(3, 3, "core.mem copy and fill take three arguments");
        const auto destination = expression(call.arguments[0]);
        if (model_.types.get(destination).kind != TypeKind::Pointer) fail("core.mem destination must be a pointer");
        const auto element = model_.types.get(destination).parameters.front();
        const bool fill = builtin == BuiltinId::MemFill;
        if (fill && element != model_.types.u8()) fail("core.mem.fill requires a u8* destination");
        if (!fill && !model_.types.is_plain_data(element)) fail("core.mem.copy requires pointers to plain data");
        const auto source = fill ? model_.types.u8() : destination;
        expression(call.arguments[1], source);
        const auto length = source_type(call.arguments[2]);
        if (!model_.types.is_integer(length)) fail("core.mem count must be an integer");
        expression(call.arguments[2], length);
        if (const auto n = constant_integer(call.arguments[2]); n &&
            (taipan_integer_negative(n->bits, model_.types.integer_width(n->type), model_.types.integer_signed(n->type))
             || n->bits > INT64_MAX)) fail("core.mem count is out of range");
        check_runtime_symbols(expr.span);
        narrowed_.clear();
        constant_initializers_.clear();
        return finish(model_.types.void_type(), {destination, source, length}, builtin);
    }
    if (const auto* math = math_function(builtin)) {
        const bool isclose = builtin == BuiltinId::MathIsclose;
        if (isclose) count(2, 4, "isclose expects two numbers and optional rel_tol and abs_tol");
        else if (!math->accepts(call.arguments.size()))
            fail(std::string("incorrect argument count for std.math.") + math->name());
        std::vector<TypeId> parameters;
        for (const auto argument : call.arguments) {
            const auto type = source_type(argument);
            if (!model_.types.is_numeric(type)) fail(std::string(math->name()) + " requires numeric arguments");
            expression(argument, type);
            parameters.push_back(type);
        }
        if (isclose) {
            for (std::size_t i = 2; i < call.arguments.size(); ++i) {
                const auto& key = call.argument_names.at(i);
                if (key != "rel_tol" && key != "abs_tol") fail("isclose tolerances require rel_tol= or abs_tol=");
                if (i == 3 && key == call.argument_names[2]) fail("duplicate isclose tolerance: " + key);
                const auto argument = call.arguments[i];
                if (const auto n = constant_integer(argument); n && taipan_integer_negative(n->bits,
                        model_.types.integer_width(n->type), model_.types.integer_signed(n->type)))
                    fail("isclose tolerances must be nonnegative");
                if (const auto x = constant_float(argument); x && *x < 0.0)
                    fail("isclose tolerances must be nonnegative");
            }
        }
        if (isclose || math->result == MathResult::Integer) check_runtime_symbols(expr.span);
        return finish(math->return_type(model_.types), parameters, builtin);
    }
    if (const auto* bits = bit_function(builtin)) {
        if (call.arguments.size() != bits->arity())
            fail(std::string("incorrect argument count for std.bits.") + bits->name());
        std::vector<TypeId> parameters;
        for (const auto argument : call.arguments) {
            // Only the value of a width-preserving operation inherits the
            // expected result type. A rotation distance has its own width.
            const bool contextual = parameters.empty() && !bits->counts() && expected && model_.types.is_integer(*expected);
            const auto type = known_type(argument).value_or(contextual ? *expected : literal_context(argument));
            if (!model_.types.is_integer(type)) fail(std::string(bits->name()) + " requires integer arguments");
            expression(argument, type);
            parameters.push_back(type);
        }
        return finish(bits->counts() ? model_.types.i64() : parameters.front(), parameters, builtin);
    }
    auto scalar_truth = [&](TypeId type) {
        return model_.types.is_numeric(type) || type == model_.types.boolean() || type == model_.types.character();
    };
    // Empty literals get a concrete element type from the operation. Other
    // sequence types retain their declared element type.
    auto sequence_type = [&](AstExprId argument, TypeId empty_element) {
        if (const auto known = known_type(argument)) return *known;
        if (const auto* array = std::get_if<AstArrayExpr>(&ast_.expr(argument).kind); array && array->elements.empty())
            return model_.types.array_type(empty_element, 0);
        return source_type(argument);
    };
    if (is_statistic(builtin)) {
        count(1, 1, "statistic requires one Array, Slice or Vec");
        const auto argument = call.arguments.front();
        const auto sequence = sequence_type(argument, model_.types.f64());
        const auto& shape = model_.types.get(sequence);
        if ((shape.kind != TypeKind::Array && shape.kind != TypeKind::Slice && !model_.types.is_vec(sequence))
                || !model_.types.is_numeric(shape.parameters.front()))
            fail("statistic requires an Array, Slice or Vec with numeric elements");
        expression(argument, sequence);
        const bool sample = builtin == BuiltinId::StatsVariance || builtin == BuiltinId::StatsStdev;
        if (const auto n = sequence_length(argument); n && *n < (sample ? 2u : 1u))
            fail(sample ? "sample statistic requires at least two elements" : "statistic requires a non-empty sequence");
        check_runtime_symbols(expr.span);
        return finish(model_.types.f64(), {sequence}, builtin);
    }
    switch (builtin) {
    case BuiltinId::Abs: {
        count(1, 1, "abs requires exactly one numeric argument");
        const auto argument = call.arguments.front();
        const auto type = known_type(argument).value_or(expected && model_.types.is_numeric(*expected) ? *expected : literal_context(argument));
        if (!model_.types.is_numeric(type)) fail("abs requires a numeric value");
        expression(argument, type);
        if (model_.types.is_integer(type)) check_runtime_symbols(expr.span);
        return finish(type, {type}, builtin);
    }
    case BuiltinId::Min: case BuiltinId::Max: case BuiltinId::Sum:
    case BuiltinId::All: case BuiltinId::Any: {
        const bool extrema = builtin == BuiltinId::Min || builtin == BuiltinId::Max;
        const bool logical = builtin == BuiltinId::All || builtin == BuiltinId::Any;
        if (extrema && call.arguments.size() >= 2) {
            std::optional<TypeId> type;
            for (const auto argument : call.arguments) if (const auto known = known_type(argument)) { type = known; break; }
            if (!type && expected && model_.types.is_numeric(*expected)) type = expected;
            if (!type) {
                type = model_.types.i64();
                for (const auto argument : call.arguments) if (literal_context(argument) == model_.types.f64()) type = model_.types.f64();
            }
            if (!model_.types.is_numeric(*type) && *type != model_.types.character()) fail("min/max require numeric or char values of one type");
            for (const auto argument : call.arguments) expression(argument, *type);
            return finish(*type, std::vector<TypeId>(call.arguments.size(), *type), builtin);
        }
        if (builtin == BuiltinId::Sum) count(1, 2, "sum requires an Array, Slice or Vec and optional start value");
        else count(1, 1, "builtin requires one Array, Slice or Vec argument");
        const auto argument = call.arguments.front();
        auto empty_element = logical ? model_.types.boolean() : expected && model_.types.is_numeric(*expected) ? *expected : model_.types.i64();
        if (builtin == BuiltinId::Sum && call.arguments.size() == 2) empty_element = source_type(call.arguments[1]);
        const auto sequence = sequence_type(argument, empty_element);
        const auto& shape = model_.types.get(sequence);
        if (shape.kind != TypeKind::Array && shape.kind != TypeKind::Slice && !model_.types.is_vec(sequence))
            fail("builtin requires an Array, Slice or Vec argument");
        const auto element = shape.parameters.front();
        if (logical ? !scalar_truth(element) : !model_.types.is_numeric(element) && !(extrema && element == model_.types.character()))
            fail(logical ? "all/any require numeric, bool or char elements" : "reduction requires numeric elements (min/max also accept char)");
        expression(argument, sequence);
        if (extrema) if (const auto length = sequence_length(argument); length && *length == 0)
            fail("min/max require a non-empty sequence");
        std::vector<TypeId> parameters{sequence};
        if (builtin == BuiltinId::Sum && call.arguments.size() == 2) {
            expression(call.arguments[1], element);
            parameters.push_back(element);
        }
        if (extrema || (builtin == BuiltinId::Sum && model_.types.is_integer(element))) check_runtime_symbols(expr.span);
        return finish(logical ? model_.types.boolean() : element, parameters, builtin);
    }
    case BuiltinId::BoolConvert: {
        count(0, 1, "bool accepts zero or one argument");
        if (call.arguments.empty()) return finish(model_.types.boolean(), {}, builtin);
        const auto argument = call.arguments.front();
        const auto type = sequence_type(argument, model_.types.i64());
        const auto kind = model_.types.get(type).kind;
        if (!scalar_truth(type) && type != model_.types.none() && type != model_.types.string() && type != model_.types.string_literal()
            && kind != TypeKind::Array && kind != TypeKind::Slice && kind != TypeKind::Buffer && kind != TypeKind::Vec && kind != TypeKind::Storage)
            fail("bool requires a number, bool, char, None, str, Array, Slice, Buffer or Vec");
        const auto normalized = type == model_.types.string_literal() ? model_.types.string() : type;
        expression(argument, normalized);
        return finish(model_.types.boolean(), {normalized}, builtin);
    }
    case BuiltinId::IntConvert: case BuiltinId::FloatConvert: {
        const bool integer = builtin == BuiltinId::IntConvert;
        count(0, integer ? 2 : 1, integer ? "int accepts a value and optional base" : "float accepts zero or one argument");
        const auto target = integer ? model_.types.i64() : model_.types.f64();
        if (call.arguments.empty()) return finish(target, {}, builtin);
        const auto argument = call.arguments.front();
        const auto source = source_type(argument);
        if (!model_.types.is_numeric(source) && source != model_.types.boolean() && source != model_.types.string()
            && !(integer && source == model_.types.character()))
            fail(integer ? "int requires a numeric, bool, char or str value" : "float requires a numeric, bool or str value");
        expression(argument, source);
        std::vector<TypeId> parameters{source};
        if (call.arguments.size() == 2) {
            if (source != model_.types.string()) fail("int with explicit base requires a str value");
            const auto base_type = source_type(call.arguments[1]);
            if (!model_.types.is_integer(base_type)) fail("int base requires an integer");
            expression(call.arguments[1], base_type);
            if (const auto base = constant_integer(call.arguments[1]))
                if (taipan_integer_negative(base->bits, model_.types.integer_width(base->type), model_.types.integer_signed(base->type))
                    || (base->bits != 0 && (base->bits < 2 || base->bits > 36))) fail("int base must be 0 or between 2 and 36");
            parameters.push_back(base_type);
        }
        if (integer || source == model_.types.string()) check_runtime_symbols(expr.span);
        const auto result = finish(target, parameters, builtin);
        if (!integer && source == model_.types.string()) (void)constant_float(id);
        return result;
    }
    case BuiltinId::Ord: case BuiltinId::Chr: {
        count(1, 1, "ord/chr require exactly one argument");
        const auto argument = call.arguments.front();
        const auto source = source_type(argument);
        if (builtin == BuiltinId::Chr ? !model_.types.is_integer(source) : source != model_.types.character() && source != model_.types.string())
            fail(builtin == BuiltinId::Chr ? "chr requires an integer Unicode scalar value" : "ord requires a char or one-scalar str");
        expression(argument, source);
        check_runtime_symbols(expr.span);
        if (builtin == BuiltinId::Chr) if (const auto value = constant_integer(argument)) {
            if (taipan_integer_negative(value->bits, model_.types.integer_width(value->type), model_.types.integer_signed(value->type))
                || !taipan_unicode_scalar_valid(value->bits)) fail("chr requires a Unicode scalar value (0..1114111 excluding surrogates)");
        }
        return finish(builtin == BuiltinId::Chr ? model_.types.string() : model_.types.i64(), {source}, builtin);
    }
    case BuiltinId::StringConvert: case BuiltinId::Bin: case BuiltinId::Oct: case BuiltinId::Hex: {
        if (builtin == BuiltinId::StringConvert) {
            count(0, 1, "str accepts zero or one argument");
            if (call.arguments.empty()) return finish(model_.types.string(), {}, builtin);
        } else count(1, 1, "bin/oct/hex require exactly one integer argument");
        const auto argument = call.arguments.front();
        const auto source = source_type(argument);
        if (builtin == BuiltinId::StringConvert) {
            if (!scalar_truth(source) && source != model_.types.string() && source != model_.types.none())
                fail("str requires a number, bool, char, str or None");
            if (source == model_.types.character()) builtin = BuiltinId::StringFromChar;
        } else if (!model_.types.is_integer(source)) fail(std::string(name) + " requires an integer");
        expression(argument, source);
        if (model_.types.is_numeric(source) || source == model_.types.character()) check_runtime_symbols(expr.span);
        return finish(model_.types.string(), {source}, builtin);
    }
    case BuiltinId::CharConvert: {
        count(1, 1, "builtin requires exactly one argument");
        const auto argument = call.arguments.front();
        const auto source = source_type(argument);
        if (!model_.types.is_integer(source) && source != model_.types.string() && source != model_.types.character())
            fail("char conversion requires an integer, str or char");
        expression(argument, source);
        check_runtime_symbols(expr.span);
        const auto type = finish(model_.types.character(), {source}, builtin);
        (void)constant_character(id);
        return type;
    }
    case BuiltinId::Length: {
        count(1, 1, "builtin requires exactly one argument");
        const auto argument = call.arguments.front();
        const auto type = sequence_type(argument, model_.types.i64());
        const auto kind = model_.types.get(type).kind;
        if (follows(type, "Sized")) return expression(generics_->sequence_call(id, argument, "length", {}), expected);
        if (kind != TypeKind::Array && kind != TypeKind::Slice && kind != TypeKind::Buffer && kind != TypeKind::Vec && kind != TypeKind::Storage
            && !model_.types.is_collection(type) && type != model_.types.string() && type != model_.types.string_literal()) fail("len requires str, Array, Slice, Buffer, Vec, HashMap or Set, or @follows(Sized)");
        const auto source = type == model_.types.string_literal() ? model_.types.string() : type;
        expression(argument, source);
        check_runtime_symbols(expr.span);
        if (model_.types.is_collection(source)) return finish(model_.types.i64(), {source}, BuiltinId::CollectionLength);
        if (model_.types.is_vec(source)) return finish(model_.types.i64(), {source}, BuiltinId::VecLength);
        return finish(model_.types.i64(), {source}, source == model_.types.buffer() ? BuiltinId::BufferLength : builtin);
    }
    case BuiltinId::Float32: case BuiltinId::Float64: case BuiltinId::IntegerConvert: {
        count(1, 1, "builtin requires exactly one argument");
        const auto integer_target = model_.types.named_integer(name);
        auto source = source_type(call.arguments.front());
        if (integer_target && !ast_.expr(call.arguments.front()).constant_type &&
            std::holds_alternative<AstIntegerExpr>(ast_.expr(call.arguments.front()).kind)) source = *integer_target;
        if (!model_.types.is_numeric(source) && !(integer_target && source == model_.types.character())) fail("numeric conversion requires a numeric value");
        expression(call.arguments.front(), source);
        const auto type = integer_target ? *integer_target : builtin == BuiltinId::Float32 ? model_.types.f32() : model_.types.f64();
        if (integer_target) check_runtime_symbols(expr.span);
        return finish(type, {source}, builtin);
    }
    case BuiltinId::TaskYield:
    case BuiltinId::TaskWaitReadable:
    case BuiltinId::TaskWaitWritable:
    case BuiltinId::TaskReadByte:
    case BuiltinId::TaskWriteByte: {
        check_runtime_symbols(expr.span);
        std::vector<TypeId> parameters;
        if (builtin != BuiltinId::TaskYield)
            parameters.push_back(model_.types.i32());
        if (builtin == BuiltinId::TaskWriteByte) parameters.push_back(model_.types.u8());
        if (call.arguments.size() != parameters.size()) {
            const auto separator = name.rfind("::");
            const auto member = separator == std::string_view::npos ? name : name.substr(separator + 2);
            fail("incorrect argument count for " + std::string(member));
        }
        for (std::size_t i = 0; i < parameters.size(); ++i) expression(call.arguments[i], parameters[i]);
        if (!parameters.empty()) {
            if (const auto amount = constant_integer(call.arguments.front()))
                if (taipan_integer_negative(amount->bits, model_.types.integer_width(parameters.front()), 1))
                    fail("file descriptor must not be negative");
        }
        return finish(builtin == BuiltinId::TaskReadByte ? model_.types.i32() : model_.types.void_type(), parameters, builtin);
    }
    case BuiltinId::Assert: {
        count(1, 1, "assert requires exactly one bool argument");
        check_runtime_symbols(expr.span);
        if (std::holds_alternative<AstIntegerExpr>(ast_.expr(call.arguments.front()).kind))
            require_type(model_.types.i64(), model_.types.boolean(), ast_.expr(call.arguments.front()).span);
        expression(call.arguments.front(), model_.types.boolean());
        return finish(model_.types.void_type(), {model_.types.boolean()}, builtin);
    }
    case BuiltinId::BufferCreate: {
        count(1, 1, "Buffer requires one size argument");
        check_runtime_symbols(expr.span);
        expression(call.arguments.front(), model_.types.i64());
        if (std::holds_alternative<AstIntegerExpr>(ast_.expr(call.arguments.front()).kind)
            && taipan_integer_negative(model_.integer_literals.at(call.arguments.front()), 64, 1)) fail("Buffer size must not be negative");
        return finish(model_.types.buffer(), {model_.types.i64()}, builtin);
    }
    case BuiltinId::Range: fail("range is currently supported only as a for iterable"); break;
    case BuiltinId::Print: {
        count(1, 1, "print requires exactly one argument");
        check_runtime_symbols(ast_.expr(call.callee).span);
        const auto argument = call.arguments.front();
        const auto type = known_type(argument).value_or(literal_context(argument));
        if (!model_.types.is_numeric(type) && type != model_.types.character() && type != model_.types.string()
            && type != model_.types.none() && type != model_.types.boolean() && type != model_.types.string_literal())
            throw DiagnosticError(DiagnosticKind::Semantic, "print requires an integer or bool or string literal argument, or f32/f64/str/char", ast_.expr(argument).span);
        expression(argument, type);
        return finish(model_.types.void_type(), {type}, builtin);
    }
    default: fail("internal builtin cannot be called directly"); break;
    }
    throw DiagnosticError(DiagnosticKind::Semantic, "unsupported builtin", expr.span);
}

}
