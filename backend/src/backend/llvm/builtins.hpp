#pragma once

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>

#include "ir/tir.hpp"
#include "taipan/semantic/bits.hpp"
#include "taipan/runtime.h"
#include "backend/llvm/math.hpp"
#include "backend/llvm/hosted.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/runtime.h"

namespace taipan {

inline std::optional<TaipanStringPredicate> string_predicate(BuiltinId builtin) {
    switch (builtin) {
    case BuiltinId::StringIsAlpha: return TAIPAN_STR_ALPHA;
    case BuiltinId::StringIsAlnum: return TAIPAN_STR_ALNUM;
    case BuiltinId::StringIsAscii: return TAIPAN_STR_ASCII;
    case BuiltinId::StringIsDecimal: return TAIPAN_STR_DECIMAL;
    case BuiltinId::StringIsDigit: return TAIPAN_STR_DIGIT;
    case BuiltinId::StringIsNumeric: return TAIPAN_STR_NUMERIC;
    case BuiltinId::StringIsSpace: return TAIPAN_STR_SPACE;
    case BuiltinId::StringIsLower: return TAIPAN_STR_LOWERCASE;
    case BuiltinId::StringIsUpper: return TAIPAN_STR_UPPERCASE;
    case BuiltinId::StringIsTitle: return TAIPAN_STR_TITLE;
    case BuiltinId::StringIsPrintable: return TAIPAN_STR_PRINTABLE;
    default: return {};
    }
}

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
    case BuiltinId::StringLower:
    case BuiltinId::StringCasefold: return true;
    default: return string_predicate(builtin).has_value();
    }
}

inline llvm::Value* vector_slot(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, llvm::Value* handle, TypeId index, llvm::Value* bits) {
    const auto callee = module.getOrInsertFunction("__taipan_vec_at", llvm::FunctionType::get(builder.getPtrTy(),
        {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty()}, false));
    return builder.CreateCall(callee, {handle, bits, builder.getInt32(types.integer_width(index)),
        builder.getInt32(types.integer_signed(index))});
}

// Match the C runtime slot layout for both contiguous and strided access.
inline llvm::Type* vector_storage_type(llvm::IRBuilder<>& builder, const TypeStore& types,
        TypeId element, llvm::Type* value_type) {
    if (element == types.string()) return builder.getPtrTy();
    if (types.is_box(element)) return llvm::StructType::get(builder.getPtrTy(), builder.getInt64Ty());
    return value_type;
}

// Vec records keep their native layout. A snapshot clones the owned leaves
// only. The same walk emits the inverse operation for replacement and drop.
template<class Type>
llvm::Value* record_payload(llvm::IRBuilder<>& builder, llvm::Module& module, const TypeStore& types,
                            TypeId id, Type& type, llvm::Value* value, bool drop,
                            std::span<llvm::Function* const> functions = {}) {
    if (types.get(id).resource) {
        // The verified store moves this handle. A read only borrows it.
        if (drop) builder.CreateCall(functions[types.get(id).releaser->value], {value});
        return value;
    }
    if (!types.is_resource(id)) return value;
    auto* ptr = builder.getPtrTy();
    auto* size = builder.getInt64Ty();
    if (id == types.string() || id == types.buffer() || types.is_vec(id) || types.is_box(id)) {
        const bool pair = id == types.string() || id == types.buffer();
        auto* data = pair ? builder.CreateExtractValue(value, 0) : value;
        if (drop) {
            const auto* name = id == types.string() ? "__taipan_str_free" : id == types.buffer() ?
                "__taipan_buffer_free" : types.is_vec(id) ? "__taipan_vec_free" : "__taipan_alloc_free";
            builder.CreateCall(module.getOrInsertFunction(name,
                llvm::FunctionType::get(builder.getVoidTy(), {ptr}, false)), {data});
            return value;
        }
        if (types.is_vec(id))
            return builder.CreateCall(module.getOrInsertFunction("__taipan_vec_clone",
                llvm::FunctionType::get(ptr, {ptr}, false)), {data});
        auto* length = pair ? builder.CreateExtractValue(value, 1)
            : builder.getInt64(module.getDataLayout().getTypeAllocSize(type(types.get(id).parameters.front())).getFixedValue());
        if (id == types.string()) {
            auto* copy = builder.CreateCall(module.getOrInsertFunction("__taipan_str_alloc",
                llvm::FunctionType::get(ptr, {size}, false)), {length});
            builder.CreateMemCpy(copy, llvm::MaybeAlign(1), data, llvm::MaybeAlign(1), length);
            return builder.CreateInsertValue(builder.CreateInsertValue(value, copy, 0), builder.getTrue(), 2);
        }
        auto* copy = builder.CreateCall(module.getOrInsertFunction("__taipan_vec_copy_bytes",
            llvm::FunctionType::get(ptr, {ptr, size}, false)), {data, length});
        return pair ? builder.CreateInsertValue(value, copy, 0) : copy;
    }
    const auto& shape = types.get(id);
    if (types.is_sum(id)) {
        // A sum stores its tag before the flattened fields. Only the active
        // variant contains initialized handles; inactive slots stay zero.
        auto* tag = builder.CreateExtractValue(value, 0);
        unsigned index = 1;
        for (unsigned variant = 0; variant < shape.variant_sizes.size(); ++variant) {
            const auto end = index + shape.variant_sizes[variant];
            for (; index < end; ++index) {
                const auto child = shape.parameters.at(index - 1);
                if (!types.is_resource(child)) continue;
                auto* before = builder.GetInsertBlock();
                auto* active = llvm::BasicBlock::Create(module.getContext(), "variant.active", before->getParent());
                auto* done = llvm::BasicBlock::Create(module.getContext(), "variant.done", before->getParent());
                builder.CreateCondBr(builder.CreateICmpEQ(tag, builder.getInt32(variant)), active, done);
                builder.SetInsertPoint(active);
                auto* field = record_payload(builder, module, types, child, type,
                                             builder.CreateExtractValue(value, index), drop, functions);
                auto* updated = drop ? value : builder.CreateInsertValue(value, field, index);
                auto* tail = builder.GetInsertBlock();
                builder.CreateBr(done);
                builder.SetInsertPoint(done);
                if (!drop) {
                    auto* merged = builder.CreatePHI(value->getType(), 2);
                    merged->addIncoming(value, before);
                    merged->addIncoming(updated, tail);
                    value = merged;
                }
            }
        }
        return value;
    }
    const auto count = shape.array_length.value_or(shape.parameters.size());
    for (unsigned i = 0; i < count; ++i) {
        const auto child = shape.parameters.at(shape.kind == TypeKind::Array ? 0 : i);
        if (!types.is_resource(child)) continue;
        auto* field = record_payload(builder, module, types, child, type, builder.CreateExtractValue(value, i), drop, functions);
        if (!drop) value = builder.CreateInsertValue(value, field, i);
    }
    return value;
}

template<class Type>
llvm::Value* create_record_vector(llvm::IRBuilder<>& builder, llvm::Module& module,
                                  const TypeStore& types, TypeId element, Type& type, uint64_t stride,
                                  std::span<llvm::Function* const> functions) {
    auto* ptr = builder.getPtrTy();
    auto emit = [&](bool drop) {
        llvm::IRBuilderBase::InsertPointGuard restore(builder);
        auto* signature = drop ? llvm::FunctionType::get(builder.getVoidTy(), {ptr}, false)
                               : llvm::FunctionType::get(builder.getVoidTy(), {ptr, ptr}, false);
        auto* fn = llvm::Function::Create(signature, llvm::Function::InternalLinkage,
            drop ? "taipan.record.drop" : "taipan.record.clone", module);
        builder.SetInsertPoint(llvm::BasicBlock::Create(module.getContext(), "entry", fn));
        auto* record = builder.CreateLoad(type(element), fn->getArg(drop ? 0 : 1));
        auto* result = record_payload(builder, module, types, element, type, record, drop, functions);
        if (!drop) builder.CreateStore(result, fn->getArg(0));
        builder.CreateRetVoid();
        return fn;
    };
    const auto create = module.getOrInsertFunction("__taipan_vec_create_record",
        llvm::FunctionType::get(ptr, {builder.getInt64Ty(), ptr, ptr}, false));
    llvm::Value* clone = llvm::ConstantPointerNull::get(ptr);
    if (!types.has_native(element)) clone = emit(false);
    return builder.CreateCall(create, {builder.getInt64(stride), clone, emit(true)});
}

// Managed elements own their storage. Pop detaches the stored
// value. Reads clone ordinary managed fields and borrow foreign handles.
template<class Type>
llvm::Value* load_vector_element(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, TypeId element, Type& type, llvm::Value* slot, bool take) {
    auto* result_type = type(element);
    if ((types.get(element).kind == TypeKind::Struct || types.is_sum(element)) && types.is_resource(element)) {
        auto* item = builder.CreateLoad(result_type, slot);
        return take ? item : record_payload(builder, module, types, element, type, item, false);
    }
    if (element == types.buffer() || types.is_box(element)) {
        auto* stored = builder.CreateLoad(vector_storage_type(builder, types, element, result_type), slot);
        auto* data = builder.CreateExtractValue(stored, 0);
        if (!take) {
            const auto copy = module.getOrInsertFunction("__taipan_vec_copy_bytes",
                llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy(), builder.getInt64Ty()}, false));
            data = builder.CreateCall(copy, {data, builder.CreateExtractValue(stored, 1)});
        }
        return types.is_box(element) ? data : builder.CreateInsertValue(stored, data, 0);
    }
    if (types.is_vec(element) && !take && !types.native_vector(element)) {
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

// Scalar operations and basic reductions lower to LLVM. Statistics, checked
// failures and text conversions can call runtime helpers. Return nullptr
// for builtins handled by a different lowering path.
template<class Type, class Definition, class ArrayStorage, class CheckedInteger>
llvm::Value* lower_core_builtin(llvm::IRBuilder<>& builder, llvm::Module& module,
        const TypeStore& types, const TirFunction& function, const TirBuiltinCall& call,
        const TirValue& value, Type&& type, Definition&& definition,
        ArrayStorage&& array_storage, CheckedInteger&& checked_integer,
        std::span<llvm::Function* const> functions) {
    auto builtin = call.builtin;
    auto argument_type = [&](std::size_t index) { return function.values.at(call.arguments.at(index).value).type; };
    auto argument = [&](std::size_t index) { return definition(call.arguments.at(index), value.span); };
    if (const auto* fn = hosted_function(builtin))
        return lower_hosted(builder, module, *fn, type(value.type), type(types.string()), argument, value.span);
    if (const auto* math = math_function(builtin)) {
        // floor/ceil/trunc of an integer must preserve all 64 bits before
        // the checked conversion, even beyond f64's exact integer range.
        if (math->result == MathResult::Integer && types.is_integer(argument_type(0)))
            builtin = BuiltinId::IntConvert;
        else return lower_math(builder, module, types, *math, call.arguments.size(), argument, argument_type, value.span);
    }
    if (const auto* bits = bit_function(builtin)) {
        auto* input = argument(0);
        auto* width = input->getType();
        auto intrinsic = [&](llvm::Intrinsic::ID id) {
            return llvm::Intrinsic::getOrInsertDeclaration(&module, id, {width});
        };
        if (bits->counts()) {
            llvm::Value* count;
            if (builtin == BuiltinId::BitsCountOnes) count = builder.CreateCall(intrinsic(llvm::Intrinsic::ctpop), {input});
            else {
                const auto op = builtin == BuiltinId::BitsLeadingZeros ? llvm::Intrinsic::ctlz : llvm::Intrinsic::cttz;
                // A zero input returns the operand width, never poison.
                count = builder.CreateCall(intrinsic(op), {input, builder.getFalse()});
            }
            return builder.CreateZExtOrTrunc(count, builder.getInt64Ty());
        }
        if (builtin == BuiltinId::BitsReverse) return builder.CreateCall(intrinsic(llvm::Intrinsic::bitreverse), {input});
        if (builtin == BuiltinId::BitsSwapBytes) {
            if (width->isIntegerTy(8)) return input;
            return builder.CreateCall(intrinsic(llvm::Intrinsic::bswap), {input});
        }
        // LLVM funnel shifts reduce the distance modulo the bit width. All
        // supported widths are powers of two, so only the low bits matter.
        const auto op = builtin == BuiltinId::BitsRotateLeft ? llvm::Intrinsic::fshl : llvm::Intrinsic::fshr;
        auto* distance = builder.CreateZExtOrTrunc(argument(1), width);
        return builder.CreateCall(intrinsic(op), {input, input, distance});
    }
    auto integer64 = [&](llvm::Value* operand, TypeId source) {
        return types.integer_signed(source) ? builder.CreateSExtOrTrunc(operand, builder.getInt64Ty())
                                           : builder.CreateZExtOrTrunc(operand, builder.getInt64Ty());
    };
    if (builtin == BuiltinId::PtrNull) return llvm::ConstantPointerNull::get(builder.getPtrTy());
    if (builtin == BuiltinId::PtrIsNull) return builder.CreateIsNull(argument(0));
    if (builtin == BuiltinId::PtrEqual) return builder.CreateICmpEQ(argument(0), argument(1));
    if (builtin == BuiltinId::PtrOffset) {
        const auto target = types.get(argument_type(0)).parameters.front();
        return builder.CreateGEP(type(target), argument(0), integer64(argument(1), argument_type(1)));
    }
    auto vec_length = [&](llvm::Value* handle) {
        const auto callee = module.getOrInsertFunction("__taipan_vec_length",
            llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
        return builder.CreateCall(callee, {handle});
    };
    if (builtin == BuiltinId::CString) {
        const auto convert = module.getOrInsertFunction("__taipan_c_string",
            llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy(), builder.getInt64Ty()}, false));
        return builder.CreateCall(convert, {builder.CreateExtractValue(argument(0), 0), builder.CreateExtractValue(argument(0), 1)});
    }
    if (builtin >= BuiltinId::CollectionCreate && builtin <= BuiltinId::SetAdd) {
        auto* ptr = builder.getPtrTy();
        auto* size = builder.getInt64Ty();
        const auto& shape = types.get(builtin == BuiltinId::CollectionCreate ? value.type : argument_type(0));
        const auto element = shape.parameters.back();
        if (builtin == BuiltinId::CollectionCreate) {
            const bool map = shape.kind == TypeKind::HashMap;
            const auto bytes = map ? module.getDataLayout().getTypeAllocSize(
                vector_storage_type(builder, types, element, type(element))).getFixedValue() : 0;
            const auto create = module.getOrInsertFunction("__taipan_collection_create",
                llvm::FunctionType::get(ptr, {size, builder.getInt32Ty()}, false));
            return builder.CreateCall(create, {builder.getInt64(bytes), builder.getInt32(map && element == types.string())});
        }
        auto* handle = argument(0);
        if (builtin == BuiltinId::CollectionLength)
            return builder.CreateCall(module.getOrInsertFunction("__taipan_collection_length",
                llvm::FunctionType::get(size, {ptr}, false)), {handle});
        auto* key = argument(1);
        llvm::Value* bytes;
        llvm::Value* length;
        if (argument_type(1) == types.string()) {
            bytes = builder.CreateExtractValue(key, 0);
            length = builder.CreateExtractValue(key, 1);
        } else {
            if (key->getType()->isIntegerTy(1)) key = builder.CreateZExt(key, builder.getInt8Ty());
            auto& entry = builder.GetInsertBlock()->getParent()->getEntryBlock();
            llvm::IRBuilder<> storage(&entry, entry.getFirstInsertionPt());
            bytes = storage.CreateAlloca(key->getType(), nullptr, "hash.key");
            builder.CreateStore(key, bytes);
            length = builder.getInt64(module.getDataLayout().getTypeStoreSize(key->getType()).getFixedValue());
        }
        const bool remove = builtin == BuiltinId::CollectionRemove;
        const auto* name = remove ? "__taipan_collection_remove" :
            builtin == BuiltinId::MapRead ? "__taipan_collection_require" :
            builtin == BuiltinId::MapWrite || builtin == BuiltinId::SetAdd ? "__taipan_collection_insert" :
            "__taipan_collection_find";
        auto* result = remove ? static_cast<llvm::Type*>(builder.getInt32Ty()) : ptr;
        auto* slot = builder.CreateCall(module.getOrInsertFunction(name,
            llvm::FunctionType::get(result, {ptr, ptr, size}, false)), {handle, bytes, length});
        if (remove) return builder.CreateICmpNE(slot, builder.getInt32(0));
        if (builtin == BuiltinId::CollectionContains) return builder.CreateIsNotNull(slot);
        if (builtin == BuiltinId::SetAdd) return slot;
        if (builtin == BuiltinId::MapWrite) {
            auto* item = argument(2);
            if (element != types.string()) return builder.CreateStore(item, slot);
            return builder.CreateCall(module.getOrInsertFunction("__taipan_vec_store_text",
                llvm::FunctionType::get(builder.getVoidTy(), {ptr, ptr, size}, false)),
                {slot, builder.CreateExtractValue(item, 0), builder.CreateExtractValue(item, 1)});
        }
        if (builtin == BuiltinId::MapRead)
            return load_vector_element(builder, module, types, element, type, slot, false);
        auto* before = builder.GetInsertBlock();
        auto* found = llvm::BasicBlock::Create(module.getContext(), "map.found", before->getParent());
        auto* done = llvm::BasicBlock::Create(module.getContext(), "map.done", before->getParent());
        builder.CreateCondBr(builder.CreateIsNotNull(slot), found, done);
        builder.SetInsertPoint(found);
        auto* empty = llvm::Constant::getNullValue(type(value.type));
        auto* some = builder.CreateInsertValue(empty, builder.getInt32(1), 0);
        some = builder.CreateInsertValue(some, load_vector_element(builder, module, types, element, type, slot, false), 1);
        builder.CreateBr(done);
        builder.SetInsertPoint(done);
        auto* merged = builder.CreatePHI(empty->getType(), 2, "map.result");
        merged->addIncoming(empty, before);
        merged->addIncoming(some, found);
        return merged;
    }
    auto resize_storage = [&](llvm::Value* handle, llvm::Value* count) {
        auto operation = module.getOrInsertFunction("__taipan_storage_reallocate",
            llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy(), builder.getInt64Ty()}, false));
        return builder.CreateCall(operation, {handle, count});
    };
    if (builtin == BuiltinId::VecCreate) {
        const auto element = types.get(value.type).parameters.front();
        const auto stride = module.getDataLayout().getTypeAllocSize(vector_storage_type(builder, types, element, type(element))).getFixedValue();
        auto reserve = [&](llvm::Value* handle) {
            if (types.is_element_storage(value.type))
                resize_storage(handle, call.arguments.empty() ? builder.getInt64(0) : argument(0));
            return handle;
        };
        if ((types.get(element).kind == TypeKind::Struct || types.is_sum(element)) && types.is_resource(element))
            return reserve(create_record_vector(builder, module, types, element, type, stride, functions));
        const auto kind = types.is_vec(element) ? TAIPAN_VEC_NESTED : element == types.string() ? TAIPAN_VEC_TEXT
            : element == types.buffer() || types.is_box(element) ? TAIPAN_VEC_BYTES : TAIPAN_VEC_PLAIN;
        const auto create = module.getOrInsertFunction("__taipan_vec_create",
            llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt64Ty(), builder.getInt32Ty()}, false));
        return reserve(builder.CreateCall(create, {builder.getInt64(stride), builder.getInt32(kind)}));
    }
    if (builtin == BuiltinId::VecLength || builtin == BuiltinId::VecAppend || builtin == BuiltinId::VecPop
        || builtin == BuiltinId::VecRead || builtin == BuiltinId::VecWrite || builtin == BuiltinId::StorageInitialize
        || builtin == BuiltinId::StorageCapacity || builtin == BuiltinId::StorageReallocate || builtin == BuiltinId::StorageRelease) {
        // All operands have already been evaluated. No element address is
        // retained across a call that can resize the backing allocation.
        const bool indexed = builtin == BuiltinId::VecRead || builtin == BuiltinId::VecWrite;
        const bool input = storage_action(builtin) == StorageAction::StoreElement;
        const auto position = call.arguments.size() - input - indexed - (builtin == BuiltinId::StorageReallocate);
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
        if (builtin == BuiltinId::StorageReallocate) return resize_storage(handle, argument(position));
        if (builtin == BuiltinId::StorageCapacity || builtin == BuiltinId::StorageRelease) {
            const bool read = builtin == BuiltinId::StorageCapacity;
            auto operation = module.getOrInsertFunction(read ? "__taipan_storage_capacity" : "__taipan_storage_release",
                llvm::FunctionType::get(read ? builder.getInt64Ty() : builder.getVoidTy(), {builder.getPtrTy()}, false));
            return builder.CreateCall(operation, {handle});
        }
        llvm::Value* slot;
        if (indexed) slot = at(position);
        else {
            const auto operation = module.getOrInsertFunction(
                builtin == BuiltinId::StorageInitialize ? "__taipan_storage_prepare" :
                builtin == BuiltinId::VecAppend ? "__taipan_vec_prepare_append" : "__taipan_vec_pop",
                llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false));
            slot = builder.CreateCall(operation, {handle});
        }
        auto store = [&]() -> llvm::Value* {
            auto* item = argument(call.arguments.size() - 1);
            if (types.native_vector(element)) {
                // The transfer certificate has already retired all owning
                // aliases. An append slot has no previous owner to release.
                if (indexed) {
                    auto free_child = module.getOrInsertFunction("__taipan_vec_free",
                        llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
                    builder.CreateCall(free_child, {builder.CreateLoad(builder.getPtrTy(), slot)});
                }
                return builder.CreateStore(item, slot);
            }
            if (types.is_vec(element)) {
                const auto store = module.getOrInsertFunction("__taipan_vec_store_vec", llvm::FunctionType::get(
                    builder.getVoidTy(), {builder.getPtrTy(), builder.getPtrTy()}, false));
                return builder.CreateCall(store, {slot, item});
            }
            if (element == types.buffer() || types.is_box(element)) {
                const auto store = module.getOrInsertFunction("__taipan_vec_store_bytes", llvm::FunctionType::get(
                    builder.getVoidTy(), {builder.getPtrTy(), builder.getPtrTy(), builder.getInt64Ty()}, false));
                if (types.is_box(element)) {
                    auto* payload = type(types.get(element).parameters.front());
                    const auto bytes = module.getDataLayout().getTypeAllocSize(payload).getFixedValue();
                    return builder.CreateCall(store, {slot, item, builder.getInt64(bytes)});
                }
                return builder.CreateCall(store, {slot, builder.CreateExtractValue(item, 0), builder.CreateExtractValue(item, 1)});
            }
            if ((types.get(element).kind == TypeKind::Struct || types.is_sum(element)) && types.is_resource(element)) {
                auto* copy = record_payload(builder, module, types, element, type, item, false);
                if (indexed) record_payload(builder, module, types, element, type, builder.CreateLoad(type(element), slot), true, functions);
                return builder.CreateStore(copy, slot);
            }
            if (element != types.string()) return builder.CreateStore(item, slot);
            const auto store = module.getOrInsertFunction("__taipan_vec_store_text", llvm::FunctionType::get(
                builder.getVoidTy(), {builder.getPtrTy(), builder.getPtrTy(), builder.getInt64Ty()}, false));
            return builder.CreateCall(store, {slot, builder.CreateExtractValue(item, 0), builder.CreateExtractValue(item, 1)});
        };
        if (input) {
            auto* written = store();
            if (indexed) return written;
            auto publish = module.getOrInsertFunction("__taipan_storage_commit",
                llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
            return builder.CreateCall(publish, {handle});
        }
        return load_vector_element(builder, module, types, element, type, slot, builtin == BuiltinId::VecPop);
    }
    auto truth = [&](llvm::Value* operand, TypeId source) -> llvm::Value* {
        if (types.is_integer(source)) return builder.CreateICmpNE(operand, llvm::ConstantInt::get(operand->getType(), 0));
        if (types.is_float(source)) return builder.CreateFCmpUNE(operand, llvm::ConstantFP::get(operand->getType(), 0.0));
        switch (types.get(source).kind) {
        case TypeKind::Bool: return operand;
        case TypeKind::NoneValue: return builder.getFalse();
        case TypeKind::Char: return builder.getTrue();
        case TypeKind::Array: return builder.getInt1(*types.get(source).array_length != 0);
        case TypeKind::Storage: case TypeKind::Vec: return builder.CreateICmpNE(vec_length(operand), builder.getInt64(0));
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
    case BuiltinId::MemSizeOf: case BuiltinId::MemAlignOf: {
        const auto& layout = module.getDataLayout();
        auto* subject = type(*call.type_argument);
        return builder.getInt64(builtin == BuiltinId::MemSizeOf ? layout.getTypeAllocSize(subject).getFixedValue()
                                                               : layout.getABITypeAlign(subject).value());
    }
    case BuiltinId::MemCopy: case BuiltinId::MemFill: {
        auto* count = integer64(argument(2), argument_type(2));
        const auto element = types.get(argument_type(0)).parameters.front();
        const auto stride = module.getDataLayout().getTypeAllocSize(type(element)).getFixedValue();
        // Sign extension followed by this unsigned comparison rejects negative
        // counts as well as byte lengths outside the addressable object range.
        fail_if(builder.CreateICmpUGT(count, builder.getInt64(INT64_MAX / (stride ? stride : 1))), false);
        auto* bytes = builder.CreateMul(count, builder.getInt64(stride));
        if (builtin == BuiltinId::MemFill)
            return builder.CreateMemSet(argument(0), argument(1), bytes, llvm::MaybeAlign());
        return builder.CreateMemMove(argument(0), llvm::MaybeAlign(), argument(1), llvm::MaybeAlign(), bytes);
    }
    case BuiltinId::TaskYield:
    case BuiltinId::TaskWaitReadable: case BuiltinId::TaskWaitWritable:
    case BuiltinId::TaskReadByte: case BuiltinId::TaskWriteByte: {
        const char* name = nullptr;
        switch (builtin) {
        case BuiltinId::TaskYield: name = "__taipan_task_yield"; break;
        case BuiltinId::TaskWaitReadable: name = "__taipan_task_wait_readable"; break;
        case BuiltinId::TaskWaitWritable: name = "__taipan_task_wait_writable"; break;
        case BuiltinId::TaskReadByte: name = "__taipan_task_read_byte"; break;
        case BuiltinId::TaskWriteByte: name = "__taipan_task_write_byte"; break;
        default: llvm_unreachable("invalid task operation");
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
    case BuiltinId::StringConvert:
    case BuiltinId::Bin:
    case BuiltinId::Oct:
    case BuiltinId::Hex:
    case BuiltinId::Chr: {
        const auto from = argument_type(0);
        auto* operand = argument(0);
        if (from == types.boolean()) {
            auto constant = [&](llvm::StringRef text) {
                auto* data = builder.CreateGlobalString(text, ".bool.string");
                return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(type(value.type)),
                    {data, builder.getInt64(text.size()), builder.getFalse()});
            };
            return builder.CreateSelect(operand, constant("True"), constant("False"));
        }
        llvm::Value* data;
        if (builtin == BuiltinId::Chr) {
            const auto scalar = module.getOrInsertFunction("__taipan_char_from_int", llvm::FunctionType::get(builder.getInt32Ty(),
                {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
            auto* point = builder.CreateCall(scalar, {integer64(operand, from), builder.getInt32(types.integer_signed(from)), builder.getInt64(value.span.start)});
            const auto runtime = module.getOrInsertFunction("__taipan_str_from_char", llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt32Ty()}, false));
            data = builder.CreateCall(runtime, {point});
        } else if (types.is_float(from)) {
            const auto runtime = module.getOrInsertFunction("__taipan_str_from_float",
                llvm::FunctionType::get(builder.getPtrTy(), {builder.getDoubleTy(), builder.getInt32Ty()}, false));
            if (from == types.f32()) operand = builder.CreateFPExt(operand, builder.getDoubleTy());
            data = builder.CreateCall(runtime, {operand, builder.getInt32(from == types.f32())});
        } else {
            const auto base = builtin == BuiltinId::Bin ? 2 : builtin == BuiltinId::Oct ? 8 : builtin == BuiltinId::Hex ? 16 : 10;
            const auto runtime = module.getOrInsertFunction("__taipan_str_from_int",
                llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty()}, false));
            data = builder.CreateCall(runtime, {integer64(operand, from), builder.getInt32(types.integer_signed(from)), builder.getInt32(base)});
        }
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
    default: if (!is_statistic(builtin)) return nullptr;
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
    } else if (types.is_vec(argument_type(0))) {
        // Borrow only during the reduction, after any start argument has run.
        const auto storage = module.getOrInsertFunction("__taipan_vec_data",
            llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false));
        data = builder.CreateCall(storage, {source});
        length = vec_length(source);
        stride = builder.getInt64(1);
    } else throw DiagnosticError(DiagnosticKind::Internal, "invalid reduction sequence", value.span);
    if (is_statistic(builtin)) {
        const auto format = types.is_float(element) ? TAIPAN_FLOAT
            : types.integer_signed(element) ? TAIPAN_SIGNED : TAIPAN_UNSIGNED;
        std::vector<llvm::Value*> args{data, length, stride, builder.getInt32(format),
            builder.getInt32(type(element)->getScalarSizeInBits()), builder.getInt64(value.span.start)};
        const char* name;
        if (builtin == BuiltinId::StatsMean) name = "__taipan_stats_mean";
        else if (builtin == BuiltinId::StatsMedian) name = "__taipan_stats_median";
        else {
            const bool sample = builtin == BuiltinId::StatsVariance || builtin == BuiltinId::StatsStdev;
            const bool stdev = builtin == BuiltinId::StatsStdev || builtin == BuiltinId::StatsPstdev;
            name = stdev ? "__taipan_stats_stdev" : "__taipan_stats_variance";
            args.push_back(builder.getInt32(sample));
        }
        std::vector<llvm::Type*> parameters;
        for (auto* arg : args) parameters.push_back(arg->getType());
        const auto runtime = module.getOrInsertFunction(name, llvm::FunctionType::get(builder.getDoubleTy(), parameters, false));
        return builder.CreateCall(runtime, args);
    }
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
