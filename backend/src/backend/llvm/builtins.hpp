#pragma once

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>

#include "ir/tir.hpp"
#include "backend/llvm/math.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {

// Explicit membership keeps adding builtins independent of enum ordering.
inline bool is_string_builtin(BuiltinId builtin) {
    switch (builtin) {
    case BuiltinId::Length:
    case BuiltinId::StringConcat:
    case BuiltinId::StringRepeat:
    case BuiltinId::StringIndex:
    case BuiltinId::StringSlice:
    case BuiltinId::StringSplit:
    case BuiltinId::StringRSplit:
    case BuiltinId::StringSplitLines:
    case BuiltinId::StringJoin:
    case BuiltinId::StringRFind:
    case BuiltinId::StringFind:
    case BuiltinId::StringCount:
    case BuiltinId::StringStartsWith:
    case BuiltinId::StringEndsWith:
    case BuiltinId::StringReplace:
    case BuiltinId::StringStrip:
    case BuiltinId::StringLStrip:
    case BuiltinId::StringRStrip:
    case BuiltinId::StringUpper:
    case BuiltinId::StringLower: return true;
    default: return false;
    }
}

inline llvm::Value* vector_slot(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, llvm::Value* handle, TypeId index, llvm::Value* bits) {
    const auto callee = module.getOrInsertFunction("__taipan_vec_at", llvm::FunctionType::get(builder.getPtrTy(),
        {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty()}, false));
    return builder.CreateCall(callee, {handle, bits, builder.getInt32(types.integer_width(index)),
        builder.getInt32(types.integer_signed(index))});
}

// Vector rows and strings own their storage. Pop detaches the stored
// value; a read through either a Vec or a Slice yields an independent value.
inline llvm::Value* load_vector_element(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, TypeId element, llvm::Type* result_type, llvm::Value* slot, bool take) {
    if (types.is_vec(element) && !take) {
        const auto clone = module.getOrInsertFunction("__taipan_vec_clone",
            llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false));
        return builder.CreateCall(clone, {builder.CreateLoad(builder.getPtrTy(), slot)});
    }
    if (element != types.string()) return builder.CreateLoad(result_type, slot);
    const auto load = module.getOrInsertFunction("__taipan_vec_load_text", llvm::FunctionType::get(
        builder.getPtrTy(), {builder.getPtrTy(), builder.getInt32Ty()}, false));
    auto* data = builder.CreateCall(load, {slot, builder.getInt32(take)});
    const auto bytes = module.getOrInsertFunction("__taipan_str_bytes",
        llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
    auto* result = builder.CreateInsertValue(llvm::PoisonValue::get(result_type), data, {0});
    result = builder.CreateInsertValue(result, builder.CreateCall(bytes, {data}), {1});
    return builder.CreateInsertValue(result, builder.getTrue(), {2});
}

// Scalar operations and reductions generate ordinary LLVM code. Only checked
// failures and Unicode construction need runtime support. Returning nullptr
// leaves an unrelated builtin to its existing lowering path.
template<class Type, class Definition, class ArrayStorage, class CheckedInteger>
llvm::Value* lower_core_builtin(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, const TirFunction& function, const TirBuiltinCall& call,
        const TirValue& value, Type&& type, Definition&& definition,
        ArrayStorage&& array_storage, CheckedInteger&& checked_integer) {
    auto builtin = call.builtin;
    auto argument_type = [&](std::size_t index) { return function.values.at(call.arguments.at(index).value).type; };
    auto argument = [&](std::size_t index) { return definition(call.arguments.at(index), value.span); };
    if (const auto* math = math_function(builtin)) {
        // floor/ceil/trunc of an integer must preserve all 64 bits before
        // the checked conversion, even beyond f64's exact integer range.
        if (math->result == MathResult::Integer && types.is_integer(argument_type(0)))
            builtin = BuiltinId::IntConvert;
        else return lower_math(builder, module, types, *math, call.arguments.size(), argument, argument_type, value.span);
    }
    auto integer64 = [&](llvm::Value* operand, TypeId source) {
        return types.integer_signed(source) ? builder.CreateSExtOrTrunc(operand, builder.getInt64Ty())
                                           : builder.CreateZExtOrTrunc(operand, builder.getInt64Ty());
    };
    auto vec_length = [&](llvm::Value* handle) {
        const auto callee = module.getOrInsertFunction("__taipan_vec_length",
            llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
        return builder.CreateCall(callee, {handle});
    };
    if (builtin == BuiltinId::VecCreate) {
        const auto element = types.get(value.type).parameters.front();
        const auto stride = module.getDataLayout().getTypeAllocSize(type(element)).getFixedValue();
        const auto create = module.getOrInsertFunction("__taipan_vec_create",
            llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt64Ty(), builder.getInt32Ty()}, false));
        return builder.CreateCall(create, {builder.getInt64(stride), builder.getInt32(types.is_vec(element) ? 2 : element == types.string())});
    }
    if (builtin == BuiltinId::VecLength || builtin == BuiltinId::VecAppend || builtin == BuiltinId::VecPop
        || builtin == BuiltinId::VecRead || builtin == BuiltinId::VecWrite) {
        // All operands have already been evaluated. No element address is
        // retained across a call that can resize the backing allocation.
        const bool indexed = builtin == BuiltinId::VecRead || builtin == BuiltinId::VecWrite;
        const bool input = builtin == BuiltinId::VecAppend || builtin == BuiltinId::VecWrite;
        const auto position = call.arguments.size() - input - indexed;
        llvm::Value* handle = argument(0);
        auto at = [&](std::size_t i) {
            const auto index = argument_type(i);
            return vector_slot(builder, module, types, handle, index, integer64(argument(i), index));
        };
        auto element = types.get(argument_type(0)).parameters.front();
        for (std::size_t i = 1; i < position; ++i) {
            handle = builder.CreateLoad(builder.getPtrTy(), at(i));
            element = types.get(element).parameters.front();
        }
        if (builtin == BuiltinId::VecLength) return vec_length(handle);
        llvm::Value* slot;
        if (indexed) slot = at(position);
        else {
            const auto operation = module.getOrInsertFunction(
                builtin == BuiltinId::VecAppend ? "__taipan_vec_append" : "__taipan_vec_pop",
                llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false));
            slot = builder.CreateCall(operation, {handle});
        }
        if (input) {
            auto* item = argument(call.arguments.size() - 1);
            if (types.is_vec(element)) {
                const auto store = module.getOrInsertFunction("__taipan_vec_store_vec", llvm::FunctionType::get(
                    builder.getVoidTy(), {builder.getPtrTy(), builder.getPtrTy()}, false));
                return builder.CreateCall(store, {slot, item});
            }
            if (element != types.string()) return builder.CreateStore(item, slot);
            const auto store = module.getOrInsertFunction("__taipan_vec_store_text", llvm::FunctionType::get(
                builder.getVoidTy(), {builder.getPtrTy(), builder.getPtrTy(), builder.getInt64Ty()}, false));
            return builder.CreateCall(store, {slot, builder.CreateExtractValue(item, 0), builder.CreateExtractValue(item, 1)});
        }
        return load_vector_element(builder, module, types, element, type(element), slot, builtin == BuiltinId::VecPop);
    }
    auto truth = [&](llvm::Value* operand, TypeId source) -> llvm::Value* {
        if (types.is_integer(source)) return builder.CreateICmpNE(operand, llvm::ConstantInt::get(operand->getType(), 0));
        if (types.is_float(source)) return builder.CreateFCmpUNE(operand, llvm::ConstantFP::get(operand->getType(), 0.0));
        switch (types.get(source).kind) {
        case TypeKind::Bool: return operand;
        case TypeKind::NoneValue: return builder.getFalse();
        case TypeKind::Char: return builder.getTrue();
        case TypeKind::Array: return builder.getInt1(*types.get(source).array_length != 0);
        case TypeKind::Vec: return builder.CreateICmpNE(vec_length(operand), builder.getInt64(0));
        case TypeKind::String:
        case TypeKind::StringLiteral:
        case TypeKind::Buffer:
        case TypeKind::Slice: {
            auto* length = builder.CreateExtractValue(operand, {1});
            return builder.CreateICmpNE(length, llvm::ConstantInt::get(length->getType(), 0));
        }
        default: throw DiagnosticError(DiagnosticKind::Internal, "invalid truth conversion", value.span);
        }
    };
    auto fail_if = [&](llvm::Value* condition, bool empty) {
        if (const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(condition); constant && constant->isZero()) return;
        auto* parent = builder.GetInsertBlock()->getParent();
        auto* failure = llvm::BasicBlock::Create(module.getContext(), empty ? "builtin.empty" : "builtin.overflow", parent);
        auto* success = llvm::BasicBlock::Create(module.getContext(), "builtin.valid", parent);
        builder.CreateCondBr(condition, failure, success);
        builder.SetInsertPoint(failure);
        if (empty) {
            const auto runtime = module.getOrInsertFunction("__taipan_builtin_empty",
                llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt64Ty()}, false));
            builder.CreateCall(runtime, {builder.getInt64(value.span.start)});
        } else {
            const auto runtime = module.getOrInsertFunction("__taipan_int_check",
                llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt32Ty(), builder.getInt64Ty()}, false));
            builder.CreateCall(runtime, {builder.getInt32(1), builder.getInt64(value.span.start)});
        }
        builder.CreateUnreachable();
        builder.SetInsertPoint(success);
    };
    switch (builtin) {
    case BuiltinId::TaskYield: case BuiltinId::SleepMs:
    case BuiltinId::TaskWaitReadable: case BuiltinId::TaskWaitWritable:
    case BuiltinId::TaskReadByte: case BuiltinId::TaskWriteByte: {
        const char* name = nullptr;
        switch (builtin) {
        case BuiltinId::TaskYield: name = "__taipan_task_yield"; break;
        case BuiltinId::SleepMs: name = "__taipan_sleep_ms"; break;
        case BuiltinId::TaskWaitReadable: name = "__taipan_task_wait_readable"; break;
        case BuiltinId::TaskWaitWritable: name = "__taipan_task_wait_writable"; break;
        case BuiltinId::TaskReadByte: name = "__taipan_task_read_byte"; break;
        case BuiltinId::TaskWriteByte: name = "__taipan_task_write_byte"; break;
        default: llvm_unreachable("invalid timer or task operation");
        }
        std::vector<llvm::Type*> parameters;
        std::vector<llvm::Value*> arguments;
        for (std::size_t i = 0; i < call.arguments.size(); ++i) {
            auto* operand = argument(i);
            if (i == 1) operand = builder.CreateZExt(operand, builder.getInt32Ty());
            parameters.push_back(operand->getType());
            arguments.push_back(operand);
        }
        parameters.push_back(builder.getInt64Ty());
        arguments.push_back(builder.getInt64(value.span.start));
        const auto runtime = module.getOrInsertFunction(name, llvm::FunctionType::get(type(value.type), parameters, false));
        return builder.CreateCall(runtime, arguments);
    }
    case BuiltinId::BoolConvert:
        return call.arguments.empty() ? builder.getFalse() : truth(argument(0), argument_type(0));
    case BuiltinId::Float32:
    case BuiltinId::Float64:
    case BuiltinId::FloatConvert: {
        if (call.arguments.empty()) return llvm::ConstantFP::get(type(value.type), 0.0);
        const auto from = argument_type(0);
        auto* operand = argument(0);
        if (from == types.string() || from == types.string_literal()) {
            const auto runtime = module.getOrInsertFunction("__taipan_parse_float", llvm::FunctionType::get(builder.getDoubleTy(),
                {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
            return builder.CreateCall(runtime, {builder.CreateExtractValue(operand, {0}), builder.CreateExtractValue(operand, {1}), builder.getInt64(value.span.start)});
        }
        if (from == value.type) return operand;
        if (types.is_float(from)) return from == types.f32() ? builder.CreateFPExt(operand, type(value.type)) : builder.CreateFPTrunc(operand, type(value.type));
        return types.integer_signed(from) ? builder.CreateSIToFP(operand, type(value.type)) : builder.CreateUIToFP(operand, type(value.type));
    }
    case BuiltinId::IntegerConvert:
    case BuiltinId::IntConvert: {
        if (call.arguments.empty()) return llvm::ConstantInt::get(type(value.type), 0);
        const auto from = argument_type(0);
        auto* operand = argument(0);
        if (from == types.string() || from == types.string_literal()) {
            const auto runtime = module.getOrInsertFunction("__taipan_parse_int", llvm::FunctionType::get(builder.getInt64Ty(),
                {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
            auto* base = call.arguments.size() == 2 ? integer64(argument(1), argument_type(1)) : builder.getInt64(10);
            return builder.CreateCall(runtime, {builder.CreateExtractValue(operand, {0}), builder.CreateExtractValue(operand, {1}), base, builder.getInt64(value.span.start)});
        }
        if (from == value.type) return operand;
        if (from == types.boolean()) return builder.CreateZExt(operand, type(value.type));
        if (from == types.character() && types.integer_width(value.type) >= (types.integer_signed(value.type) ? 64u : 32u))
            return builder.CreateZExtOrBitCast(operand, type(value.type));
        if (types.is_integer(from) &&
            ((types.integer_signed(from) == types.integer_signed(value.type) && types.integer_width(value.type) >= types.integer_width(from))
             || (!types.integer_signed(from) && types.integer_signed(value.type) && types.integer_width(value.type) > types.integer_width(from))))
            return builder.CreateIntCast(operand, type(value.type), types.integer_signed(from));
        std::vector<llvm::Value*> arguments;
        std::vector<llvm::Type*> parameters;
        if (types.is_float(from)) {
            arguments = {from == types.f32() ? builder.CreateFPExt(operand, builder.getDoubleTy()) : operand};
            parameters = {builder.getDoubleTy()};
        } else {
            arguments = {integer64(operand, from), builder.getInt32(from == types.character() ? 32 : types.integer_width(from)), builder.getInt32(types.integer_signed(from))};
            parameters = {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty()};
        }
        arguments.insert(arguments.end(), {builder.getInt32(types.integer_width(value.type)), builder.getInt32(types.integer_signed(value.type)), builder.getInt64(value.span.start)});
        parameters.insert(parameters.end(), {builder.getInt32Ty(), builder.getInt32Ty(), builder.getInt64Ty()});
        const auto runtime = module.getOrInsertFunction(types.is_float(from) ? "__taipan_int_from_float" : "__taipan_int_convert",
            llvm::FunctionType::get(builder.getInt64Ty(), parameters, false));
        return builder.CreateTruncOrBitCast(builder.CreateCall(runtime, arguments), type(value.type));
    }
    case BuiltinId::Abs: {
        auto* operand = argument(0);
        if (types.is_float(value.type)) {
            const auto intrinsic = llvm::Intrinsic::getOrInsertDeclaration(&module, llvm::Intrinsic::fabs, {operand->getType()});
            return builder.CreateCall(intrinsic, {operand});
        }
        if (!types.integer_signed(value.type)) return operand;
        auto* minimum = llvm::ConstantInt::get(operand->getType(), llvm::APInt::getSignedMinValue(types.integer_width(value.type)));
        fail_if(builder.CreateICmpEQ(operand, minimum), false);
        auto* negative = builder.CreateICmpSLT(operand, llvm::ConstantInt::get(operand->getType(), 0));
        // Negation has no nsw flag; the MIN case is excluded before this code.
        return builder.CreateSelect(negative, builder.CreateNeg(operand), operand);
    }
    case BuiltinId::Ord: {
        auto* operand = argument(0);
        if (argument_type(0) != types.character()) {
            const auto runtime = module.getOrInsertFunction("__taipan_char_from_str", llvm::FunctionType::get(builder.getInt32Ty(),
                {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
            operand = builder.CreateCall(runtime, {builder.CreateExtractValue(operand, {0}), builder.CreateExtractValue(operand, {1}), builder.getInt64(value.span.start)});
        }
        return builder.CreateZExt(operand, builder.getInt64Ty());
    }
    case BuiltinId::Chr: {
        const auto scalar = module.getOrInsertFunction("__taipan_char_from_int", llvm::FunctionType::get(builder.getInt32Ty(),
            {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
        auto* point = builder.CreateCall(scalar, {integer64(argument(0), argument_type(0)), builder.getInt32(types.integer_signed(argument_type(0))), builder.getInt64(value.span.start)});
        const auto runtime = module.getOrInsertFunction("__taipan_str_from_char", llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt32Ty()}, false));
        auto* data = builder.CreateCall(runtime, {point});
        const auto bytes = module.getOrInsertFunction("__taipan_str_bytes", llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
        auto* result = builder.CreateInsertValue(llvm::PoisonValue::get(type(value.type)), data, {0});
        result = builder.CreateInsertValue(result, builder.CreateCall(bytes, {data}), {1});
        return builder.CreateInsertValue(result, builder.getTrue(), {2});
    }
    case BuiltinId::Min:
    case BuiltinId::Max:
    case BuiltinId::Sum:
    case BuiltinId::All:
    case BuiltinId::Any: break;
    default: return nullptr;
    }

    const bool extremum = builtin == BuiltinId::Min || builtin == BuiltinId::Max;
    const bool logical = builtin == BuiltinId::All || builtin == BuiltinId::Any;
    auto select_extremum = [&](llvm::Value* first, llvm::Value* next, TypeId element) {
        llvm::Value* better;
        const bool minimum = builtin == BuiltinId::Min;
        if (types.is_float(element)) better = minimum ? builder.CreateFCmpOLT(next, first) : builder.CreateFCmpOGT(next, first);
        else if (types.integer_signed(element)) better = minimum ? builder.CreateICmpSLT(next, first) : builder.CreateICmpSGT(next, first);
        else better = minimum ? builder.CreateICmpULT(next, first) : builder.CreateICmpUGT(next, first);
        // Ordered comparison preserves the first argument on ties and NaNs.
        return builder.CreateSelect(better, next, first);
    };
    if (extremum && call.arguments.size() > 1) {
        auto* result = argument(0);
        for (std::size_t index = 1; index < call.arguments.size(); ++index)
            result = select_extremum(result, argument(index), value.type);
        return result;
    }

    const auto& sequence = types.get(argument_type(0));
    const auto element = sequence.parameters.at(0);
    auto* source = argument(0);
    llvm::Value *data, *length, *stride;
    if (sequence.kind == TypeKind::Array) {
        data = array_storage(call.arguments.at(0), value.span);
        length = builder.getInt64(*sequence.array_length);
        stride = builder.getInt64(1);
    } else if (sequence.kind == TypeKind::Slice) {
        data = builder.CreateExtractValue(source, {0});
        length = builder.CreateExtractValue(source, {1});
        stride = builder.CreateExtractValue(source, {2});
    } else throw DiagnosticError(DiagnosticKind::Internal, "invalid reduction sequence", value.span);
    if (extremum) fail_if(builder.CreateICmpEQ(length, builder.getInt64(0)), true);

    llvm::Value* initial;
    if (extremum) initial = builder.CreateLoad(type(element), data);
    else if (logical) initial = builder.getInt1(builtin == BuiltinId::All);
    else initial = call.arguments.size() == 2 ? argument(1) : llvm::Constant::getNullValue(type(element));
    auto* parent = builder.GetInsertBlock()->getParent();
    auto* previous = builder.GetInsertBlock();
    auto* header = llvm::BasicBlock::Create(module.getContext(), "builtin.reduce", parent);
    auto* body = llvm::BasicBlock::Create(module.getContext(), "builtin.element", parent);
    auto* done = llvm::BasicBlock::Create(module.getContext(), "builtin.done", parent);
    builder.CreateBr(header);
    builder.SetInsertPoint(header);
    auto* index = builder.CreatePHI(builder.getInt64Ty(), 2, "builtin.index");
    auto* result = builder.CreatePHI(type(value.type), 2, "builtin.result");
    index->addIncoming(builder.getInt64(extremum ? 1 : 0), previous);
    result->addIncoming(initial, previous);
    builder.CreateCondBr(builder.CreateICmpULT(index, length), body, done);
    builder.SetInsertPoint(body);
    auto* pointer = builder.CreateInBoundsGEP(type(element), data, builder.CreateMul(index, stride));
    auto* item = builder.CreateLoad(type(element), pointer);
    llvm::Value* next;
    if (extremum) next = select_extremum(result, item, element);
    else if (logical) next = truth(item, element);
    else next = types.is_float(element) ? builder.CreateFAdd(result, item)
        : checked_integer(BinaryOp::Add, result, item, element, value.span);
    auto* evaluated = builder.GetInsertBlock();
    if (logical) {
        auto* advance = llvm::BasicBlock::Create(module.getContext(), "builtin.advance", parent);
        builder.CreateCondBr(builtin == BuiltinId::All ? builder.CreateNot(next) : next, done, advance);
        builder.SetInsertPoint(advance);
    }
    auto* backedge = builder.GetInsertBlock();
    auto* incremented = builder.CreateAdd(index, builder.getInt64(1));
    builder.CreateBr(header);
    index->addIncoming(incremented, backedge);
    result->addIncoming(next, backedge);
    builder.SetInsertPoint(done);
    if (!logical) return result;
    auto* stopped = builder.CreatePHI(type(value.type), 2, "builtin.shortcircuit");
    stopped->addIncoming(result, header);
    stopped->addIncoming(next, evaluated);
    return stopped;
}

} // namespace taipan
