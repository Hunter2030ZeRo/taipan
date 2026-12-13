#pragma once

#include "taipan/semantic/math.hpp"
#include "taipan/support/diagnostic.hpp"
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>
#include <numbers>

namespace taipan {

// The hosted implementation uses the platform's double-precision ABI.
// Predicates, scaling and operations with portable LLVM support stay in IR.
template<class Argument, class ArgumentType>
llvm::Value* lower_math(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, const MathFunction& math, std::size_t arity,
        Argument argument, ArgumentType argument_type, Span span) {
    auto* fp = builder.getDoubleTy();
    auto number = [&](std::size_t index) -> llvm::Value* {
        const auto from = argument_type(index);
        auto* value = argument(index);
        if (from == types.f64()) return value;
        if (from == types.f32()) return builder.CreateFPExt(value, fp);
        return types.integer_signed(from) ? builder.CreateSIToFP(value, fp) : builder.CreateUIToFP(value, fp);
    };
    auto* x = number(0);
    auto intrinsic = [&](llvm::Intrinsic::ID id, llvm::ArrayRef<llvm::Value*> args) {
        return builder.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&module, id, {fp}), args);
    };
    switch (math.builtin) {
    case BuiltinId::MathSqrt: return intrinsic(llvm::Intrinsic::sqrt, {x});
    case BuiltinId::MathFabs: return intrinsic(llvm::Intrinsic::fabs, {x});
    case BuiltinId::MathCopysign: return intrinsic(llvm::Intrinsic::copysign, {x, number(1)});
    case BuiltinId::MathIsnan: return builder.CreateFCmpUNO(x, x);
    case BuiltinId::MathIsinf: return builder.CreateFCmpOEQ(intrinsic(llvm::Intrinsic::fabs, {x}), llvm::ConstantFP::getInfinity(fp));
    case BuiltinId::MathIsfinite: return builder.CreateFCmpOLT(intrinsic(llvm::Intrinsic::fabs, {x}), llvm::ConstantFP::getInfinity(fp));
    case BuiltinId::MathIsclose: {
        auto* y = number(1);
        auto* rel = number(2);
        auto* abs = number(3);
        auto* zero = llvm::ConstantFP::get(fp, 0);
        auto* negative = builder.CreateOr(builder.CreateFCmpOLT(rel, zero), builder.CreateFCmpOLT(abs, zero));
        if (const auto* flag = llvm::dyn_cast<llvm::ConstantInt>(negative); !flag || !flag->isZero()) {
            auto* parent = builder.GetInsertBlock()->getParent();
            auto* failure = llvm::BasicBlock::Create(module.getContext(), "isclose.invalid", parent);
            auto* valid = llvm::BasicBlock::Create(module.getContext(), "isclose.valid", parent);
            builder.CreateCondBr(negative, failure, valid);
            builder.SetInsertPoint(failure);
            const auto error = module.getOrInsertFunction("__taipan_builtin_error",
                llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy(), builder.getInt64Ty()}, false));
            auto* message = builder.CreateGlobalString("isclose tolerances must be nonnegative");
            builder.CreateCall(error, {message, builder.getInt64(span.start)});
            builder.CreateUnreachable();
            builder.SetInsertPoint(valid);
        }
        auto magnitude = [&](llvm::Value* a) { return intrinsic(llvm::Intrinsic::fabs, {a}); };
        auto* ax = magnitude(x);
        auto* ay = magnitude(y);
        auto* infinity = llvm::ConstantFP::getInfinity(fp);
        auto* finite = builder.CreateAnd(builder.CreateFCmpOLT(ax, infinity), builder.CreateFCmpOLT(ay, infinity));
        auto* scale = builder.CreateSelect(builder.CreateFCmpOGT(ax, ay), ax, ay);
        auto* delta = magnitude(builder.CreateFSub(x, y));
        auto* near = builder.CreateOr(builder.CreateFCmpOLE(delta, abs),
                                      builder.CreateFCmpOLE(delta, builder.CreateFMul(rel, scale)));
        // Same-sign infinities compare equal. NaNs never do.
        return builder.CreateOr(builder.CreateFCmpOEQ(x, y), builder.CreateAnd(finite, near));
    }
    case BuiltinId::MathDegrees: return builder.CreateFMul(x, llvm::ConstantFP::get(fp, 180.0 / std::numbers::pi));
    case BuiltinId::MathRadians: return builder.CreateFMul(x, llvm::ConstantFP::get(fp, std::numbers::pi / 180.0));
    default: break;
    }

    auto* signature = llvm::FunctionType::get(fp, std::vector<llvm::Type*>(math.arity, fp), false);
    if (const auto* existing = module.getFunction(math.name()); existing && existing->getFunctionType() != signature)
        throw DiagnosticError(DiagnosticKind::Semantic, std::string("incompatible libm declaration for ") + math.name(), span);
    const auto callee = module.getOrInsertFunction(math.name(), signature);
    if (math.arity == 2) return builder.CreateCall(callee, {x, number(1)});
    auto* result = builder.CreateCall(callee, {x});
    if (math.builtin == BuiltinId::MathLog && arity == 2)
        return builder.CreateFDiv(result, builder.CreateCall(callee, {number(1)}));
    if (math.result != MathResult::Integer) return result;
    const auto convert = module.getOrInsertFunction("__taipan_int_from_float", llvm::FunctionType::get(builder.getInt64Ty(),
        {fp, builder.getInt32Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
    return builder.CreateCall(convert, {result, builder.getInt32(64), builder.getInt32(1), builder.getInt64(span.start)});
}

}
