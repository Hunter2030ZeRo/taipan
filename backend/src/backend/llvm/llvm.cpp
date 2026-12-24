#include <llvm/Analysis/ModuleSummaryAnalysis.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/MD5.h>
#include <llvm/Transforms/Utils/SplitModule.h>
#include "backend/llvm/llvm.hpp"
#include "backend/llvm/incremental.hpp"
#include "backend/llvm/builtins.hpp"
#include "analysis/release.hpp"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Target/TargetMachine.h>
#include <algorithm>
#include <memory>
#include <mutex>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <llvm/ADT/APFloat.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/IR/Intrinsics.h>
#include "taipan/support/integer.h"
#include "taipan/support/array.h"
#include "taipan/runtime.h"
#include "taipan/support/diagnostic.hpp"

namespace taipan {

// Keep the cross runtime boundary explicit for --check and IR/object output
// as well as ELF builds. A missing provider must never select the host's ABI.
static void require_cross_runtime(std::string_view name, Span span) {
    static const std::set<std::string_view> supported{
        "__taipan_print", "__taipan_assert", "__taipan_str_free", "__taipan_str_len",
        "__taipan_int_check", "__taipan_int_binary", "__taipan_int_ratio", "__taipan_int_convert",
        "__taipan_int_from_float", "__taipan_check_shift", "__taipan_check_range_step",
        "__taipan_builtin_empty", "__taipan_array_index", "__taipan_slice_index", "__taipan_slice_normalize",
        "memcpy", "memmove", "memset",
    };
    if (!supported.contains(name))
        throw DiagnosticError(DiagnosticKind::Semantic,
            "cross target lacks runtime support for " + std::string(name), span);
}

static void validate_cross_runtime(const llvm::Module& module) {
    for (const auto& fn : module) {
        if (!fn.isDeclaration() || fn.isIntrinsic() || fn.use_empty()) continue;
        require_cross_runtime(std::string_view(fn.getName()), {});
    }
}

std::string emit_llvm(const Tir& tir, const MemoryPlan& plan, bool object, std::string_view entrypoint,
                      const std::vector<std::string>& bridges, const CodegenOptions& options,
                      std::vector<std::string>* partitions) {
    if (plan.functions.size() != tir.functions.size()) {
        throw DiagnosticError(DiagnosticKind::Internal, "invalid memory plan in LLVM lowering", {});
    }
    std::vector<TirControlFlow> flows(tir.functions.size());
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        if (function.foreign) continue;
        const auto& memory = plan.functions[i];
        // Preserve detailed structural diagnostics before certificate checking.
        flows[i] = analyze_control_flow(function);
        if (memory.places.size() != function.places.size()
                || memory.initialized_in.size() != function.blocks.size()
                || memory.array_backings.size() != function.values.size()) {
            throw DiagnosticError(DiagnosticKind::Internal, "invalid memory plan in LLVM lowering", {});
        }
        for (const auto& initialized : memory.initialized_in)
            if (initialized.size() != function.places.size())
                throw DiagnosticError(DiagnosticKind::Internal, "invalid memory plan in LLVM lowering", {});
    }
    if (!verify_initialization(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the initialization certificate in LLVM lowering", {});
    if (!verify_value_definitions(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the value definition certificate in LLVM lowering", {});
    if (!verify_resource_carriers(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the resource carrier certificate in LLVM lowering", {});
    check_lock_lifetimes(tir);
    if (!verify_execution_lifetimes(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the execution lifetime certificate in LLVM lowering", {});
    if (!verify_array_identities(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the array identity certificate in LLVM lowering", {});
    if (!verify_managed_identities(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the managed identity certificate in LLVM lowering", {});
    if (!verify_buffer_bounds(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the Buffer bounds certificate in LLVM lowering", {});
    if (!verify_buffer_lifetimes(tir, plan))
        throw DiagnosticError(DiagnosticKind::Internal, "memprove rejected the physical Buffer lifetime certificate in LLVM lowering", {});
    if (options.used_units) *options.used_units = 1;
    llvm::LLVMContext context;
    llvm::Module module("taipan", context);
    static std::once_flag initialization;
    std::call_once(initialization, [] {
        if (llvm::InitializeNativeTarget() || llvm::InitializeNativeTargetAsmPrinter()) {
            throw DiagnosticError(DiagnosticKind::Internal, "cannot initialize native LLVM target", {});
        }
#ifdef TAIPAN_CROSS_AARCH64
        LLVMInitializeAArch64TargetInfo();
        LLVMInitializeAArch64Target();
        LLVMInitializeAArch64TargetMC();
        LLVMInitializeAArch64AsmPrinter();
#endif
#ifdef TAIPAN_CROSS_RISCV64
        LLVMInitializeRISCVTargetInfo();
        LLVMInitializeRISCVTarget();
        LLVMInitializeRISCVTargetMC();
        LLVMInitializeRISCVAsmPrinter();
#endif
    });
    const bool cross = !options.target_triple.empty();
    const llvm::Triple triple(cross ? std::string(options.target_triple) : llvm::sys::getDefaultTargetTriple());
    if (cross && !bridges.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not support foreign bridges", {});
    std::string target_error;
    const auto* target_description = llvm::TargetRegistry::lookupTarget(triple, target_error);
    if (!target_description) throw DiagnosticError(DiagnosticKind::Internal, target_error, {});
    llvm::TargetOptions target_options;
    const bool rv64 = cross && triple.getArch() == llvm::Triple::riscv64;
    const auto features = rv64 ? "+m,+a,+f,+d,+c" : "";
    if (rv64) {
        target_options.MCOptions.ABIName = "lp64d";
        module.addModuleFlag(llvm::Module::Error, "target-abi", llvm::MDString::get(context, "lp64d"));
    }
    std::unique_ptr<llvm::TargetMachine> machine(target_description->createTargetMachine(
        triple, rv64 ? "generic-rv64" : "generic", features, target_options, llvm::Reloc::PIC_));
    if (!machine) throw DiagnosticError(DiagnosticKind::Internal, "cannot create target machine", {});
    module.setTargetTriple(triple);
    module.setDataLayout(machine->createDataLayout());
    llvm::IRBuilder<> builder(context);
    auto* size_type = builder.getIntPtrTy(module.getDataLayout());
    if (size_type->getBitWidth() != tir.types.integer_width(tir.types.usize()))
        throw DiagnosticError(DiagnosticKind::Semantic, "this compiler requires a target with 64-bit pointers", {});
    auto* string_type = llvm::StructType::get(builder.getPtrTy(), size_type);
    auto* buffer_type = llvm::StructType::get(builder.getPtrTy(), builder.getInt64Ty());
    auto* slice_type = llvm::StructType::get(builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty());
    auto* slice_bounds_type = llvm::StructType::get(builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt64Ty());
    auto* managed_string_type = llvm::StructType::get(builder.getPtrTy(), builder.getInt64Ty(), builder.getInt1Ty());
    std::map<TypeId, llvm::StructType*> structures;
    std::map<llvm::Constant*, llvm::GlobalVariable*> constant_arrays;
    auto constant_array = [&](llvm::Constant* value) {
        const auto found = constant_arrays.find(value);
        if (found != constant_arrays.end()) return found->second;
        auto* storage = new llvm::GlobalVariable(module, value->getType(), true, llvm::GlobalValue::PrivateLinkage, value, ".array.value");
        constant_arrays.emplace(value, storage);
        return storage;
    };
    std::function<llvm::Type*(TypeId)> type = [&](TypeId id) -> llvm::Type* {
        switch (tir.types.get(id).kind) {
        case TypeKind::I32:
        case TypeKind::U32:
        case TypeKind::Char: return builder.getInt32Ty();
        case TypeKind::I8: case TypeKind::U8: return builder.getInt8Ty();
        case TypeKind::I16: case TypeKind::U16: return builder.getInt16Ty();
        case TypeKind::I64: case TypeKind::U64: return builder.getInt64Ty();
        case TypeKind::ISize: case TypeKind::USize: return size_type;
        case TypeKind::Bool: return builder.getInt1Ty();
        case TypeKind::F32: return builder.getFloatTy();
        case TypeKind::F64: return builder.getDoubleTy();
        case TypeKind::String: return managed_string_type;
        case TypeKind::Void: return builder.getVoidTy();
        case TypeKind::StringLiteral: return string_type;
        case TypeKind::Mutex:
        case TypeKind::RwLock:
        case TypeKind::Box:
        case TypeKind::HashMap:
        case TypeKind::Set:
        case TypeKind::Storage: case TypeKind::Vec: return builder.getPtrTy();
        case TypeKind::Buffer: return buffer_type;
        case TypeKind::Pointer:
        case TypeKind::Executor:
        case TypeKind::Task: return builder.getPtrTy();
        case TypeKind::Slice: return slice_type;
        case TypeKind::Array: {
            const auto& array = tir.types.get(id);
            auto* element = type(array.parameters.front());
            const auto bytes = module.getDataLayout().getTypeAllocSize(element).getFixedValue();
            if (bytes && *array.array_length > static_cast<std::uint64_t>(INT64_MAX) / bytes)
                throw DiagnosticError(DiagnosticKind::Semantic, "array object exceeds native addressable size", {});
            return llvm::ArrayType::get(element, *array.array_length);
        }
        case TypeKind::NoneValue: return llvm::StructType::get(context);
        case TypeKind::Enum:
        case TypeKind::Optional:
        case TypeKind::Struct: {
            if (const auto found = structures.find(id); found != structures.end()) return found->second;
            const auto& structure = tir.types.get(id);
            auto* result = llvm::StructType::create(context, "taipan." + structure.nominal_name);
            structures.emplace(id, result);
            std::vector<llvm::Type*> fields;
            if (tir.types.is_sum(id)) fields.push_back(builder.getInt32Ty());
            for (const auto field : structure.parameters) fields.push_back(type(field));
            result->setBody(fields);
            return result;
        }
        default: throw DiagnosticError(DiagnosticKind::Internal, "non-concrete type reached backend", {});
        }
    };
    auto integer64 = [&](llvm::Value* operand, TypeId id) -> llvm::Value* {
        return tir.types.integer_signed(id) ? builder.CreateSExtOrTrunc(operand, builder.getInt64Ty())
                                           : builder.CreateZExtOrTrunc(operand, builder.getInt64Ty());
    };
    auto checked_integer = [&](BinaryOp operation, llvm::Value* lhs, llvm::Value* rhs, TypeId id, Span span) -> llvm::Value* {
        const bool sign = tir.types.integer_signed(id);
        if (const auto* a = llvm::dyn_cast<llvm::ConstantInt>(lhs))
            if (const auto* b = llvm::dyn_cast<llvm::ConstantInt>(rhs)) {
                std::uint64_t bits;
                const auto op = operation == BinaryOp::Add ? TAIPAN_INT_ADD : operation == BinaryOp::Subtract ? TAIPAN_INT_SUB : TAIPAN_INT_MUL;
                if (!taipan_integer_calculate(op, a->getZExtValue(), b->getZExtValue(), tir.types.integer_width(id), sign, &bits))
                    return llvm::ConstantInt::get(lhs->getType(), bits);
            }
        const auto intrinsic = operation == BinaryOp::Add ? (sign ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow)
            : operation == BinaryOp::Subtract ? (sign ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow)
            : (sign ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow);
        const auto function = llvm::Intrinsic::getOrInsertDeclaration(&module, intrinsic, {lhs->getType()});
        auto* checked = builder.CreateCall(function, {lhs, rhs});
        const auto guard = module.getOrInsertFunction("__taipan_int_check",
            llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt32Ty(), builder.getInt64Ty()}, false));
        auto* parent = builder.GetInsertBlock()->getParent();
        auto* failure = llvm::BasicBlock::Create(context, "integer.overflow", parent);
        auto* success = llvm::BasicBlock::Create(context, "integer.valid", parent);
        builder.CreateCondBr(builder.CreateExtractValue(checked, {1}), failure, success);
        builder.SetInsertPoint(failure);
        builder.CreateCall(guard, {builder.getInt32(1), builder.getInt64(span.start)});
        builder.CreateUnreachable();
        builder.SetInsertPoint(success);
        return builder.CreateExtractValue(checked, {0});
    };
    std::vector<llvm::Function*> functions;
    std::vector<bool> called(tir.functions.size());
    std::set<std::string_view> runtime_symbols;
    for (const auto& function : tir.functions) for (const auto& value : function.values) {
        if (const auto* call = std::get_if<TirCall>(&value.kind)) called.at(call->function.value) = true;
        if (const auto* call = std::get_if<TirBuiltinCall>(&value.kind)) {
            const auto op = call->builtin;
            if (op == BuiltinId::BoxCreate || op == BuiltinId::AllocAllocate || op == BuiltinId::AllocDeallocate)
                runtime_symbols.insert({"calloc", "free", "strlen", "write", "_Exit"});
            if (op == BuiltinId::SyncCreate || op == BuiltinId::SyncRead || op == BuiltinId::SyncWrite)
                runtime_symbols.insert({"calloc", "free", "strlen", "write", "_Exit", "pthread_mutex_init",
                    "pthread_mutex_lock", "pthread_mutex_unlock", "pthread_mutex_destroy", "pthread_rwlock_init",
                    "pthread_rwlock_rdlock", "pthread_rwlock_wrlock", "pthread_rwlock_unlock", "pthread_rwlock_destroy"});
            if (op == BuiltinId::MemCopy) runtime_symbols.insert("memmove");
            if (op == BuiltinId::MemFill) runtime_symbols.insert("memset");
            if (const auto* math = math_function(op)) runtime_symbols.insert(math->name());
            if (const auto* fn = hosted_function(op)) reserve_hosted_symbols(*fn, runtime_symbols);
            if (is_statistic(op)) {
                runtime_symbols.insert({"abort", "memcpy", "strlen", "write", "_Exit"});
                if (op == BuiltinId::StatsMedian) runtime_symbols.insert({"malloc", "free", "qsort"});
                if (op == BuiltinId::StatsStdev || op == BuiltinId::StatsPstdev) runtime_symbols.insert("sqrtl");
            }
            if (op == BuiltinId::StringConvert || op == BuiltinId::Bin || op == BuiltinId::Oct || op == BuiltinId::Hex) {
                runtime_symbols.insert({"malloc", "free", "memcpy", "strlen", "write", "_Exit"});
                if (tir.types.is_float(function.values.at(call->arguments.at(0).value).type))
                    runtime_symbols.insert({"newlocale", "uselocale", "freelocale", "snprintf"});
            }
        }
        if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) called.at(task->function.value) = true;
    }
    for (const auto& function : tir.functions) {
        if (cross && function.foreign)
            throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not support foreign declarations", {});
        if (cross && (function.name == "_start" || function.name == "memcpy"
                || function.name == "memmove" || function.name == "memset"))
            throw DiagnosticError(DiagnosticKind::Semantic, function.name + " is reserved for the cross runtime", {});
        if (function.foreign && !called.at(function.id.value)) {
            functions.push_back(nullptr);
            continue;
        }
        std::vector<llvm::Type*> parameters;
        for (const auto parameter : function.parameters) parameters.push_back(type(parameter));
        llvm::Type* result_type = type(function.return_type);
        if (function.foreign && function.foreign->bridge) {
            parameters = {builder.getPtrTy(), builder.getPtrTy()};
            result_type = builder.getVoidTy();
        }
        if (function.mutates_receiver) {
            std::vector<llvm::Type*> results{type(function.parameters.at(0))};
            if (function.return_type != tir.types.void_type()) results.push_back(result_type);
            result_type = llvm::StructType::get(context, results);
        }
        // A Taipan function named sin or qsort must not interpose a library
        // call emitted by the compiler or by the linked runtime object.
        auto symbol = function.foreign ? function.foreign->symbol : function.name;
        if (!function.foreign && runtime_symbols.contains(symbol)) symbol = "__taipan.local." + symbol;
        if (auto* existing = module.getFunction(symbol); existing && function.foreign) {
            bool compatible = false;
            for (std::size_t j = 0; j < functions.size(); ++j) if (functions[j] == existing && tir.functions[j].foreign) {
                compatible = tir.functions[j].parameters == function.parameters && tir.functions[j].return_type == function.return_type
                    && tir.functions[j].foreign->c_strings == function.foreign->c_strings
                    && existing->getFunctionType() == llvm::FunctionType::get(result_type, parameters, false);
                break;
            }
            if (!compatible) throw DiagnosticError(DiagnosticKind::Semantic, "conflicting external declarations for symbol: " + symbol, {});
            functions.push_back(existing);
            continue;
        }
        functions.push_back(llvm::Function::Create(
            llvm::FunctionType::get(result_type, parameters, false),
            llvm::Function::ExternalLinkage, symbol, module));
        if (functions.back()->getName() != symbol)
            throw DiagnosticError(DiagnosticKind::Semantic, "conflicting external symbol", {});
        if (function.foreign && !function.foreign->bridge) {
            auto extension = [&](TypeId id) -> std::optional<llvm::Attribute::AttrKind> {
                if (id == tir.types.boolean()) return llvm::Attribute::ZExt;
                if (tir.types.is_integer(id) && tir.types.integer_width(id) < 32)
                    return tir.types.integer_signed(id) ? llvm::Attribute::SExt : llvm::Attribute::ZExt;
                return {};
            };
            if (const auto attribute = extension(function.return_type)) functions.back()->addRetAttr(*attribute);
            for (std::size_t i = 0; i < function.parameters.size(); ++i)
                if (const auto attribute = extension(function.parameters[i])) functions.back()->addParamAttr(i, *attribute);
        }
        if (function.inline_hint) functions.back()->addFnAttr(llvm::Attribute::InlineHint);
    }
    // One drop function per concrete owning Box. Publish the declaration
    // before descending into its payload so mutually recursive types terminate.
    std::map<TypeId, llvm::Function*> box_drops;
    std::function<llvm::Function*(TypeId)> box_drop = [&](TypeId box) {
        if (auto it = box_drops.find(box); it != box_drops.end()) return it->second;
        llvm::IRBuilderBase::InsertPointGuard restore(builder);
        auto* signature = llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false);
        auto* drop = llvm::Function::Create(signature, llvm::Function::InternalLinkage, "taipan.box.drop", module);
        box_drops.emplace(box, drop);
        auto* start = llvm::BasicBlock::Create(context, "entry", drop);
        auto* next = llvm::BasicBlock::Create(context, "next", drop);
        auto* body = llvm::BasicBlock::Create(context, "payload", drop);
        auto* done = llvm::BasicBlock::Create(context, "done", drop);
        builder.SetInsertPoint(start);
        builder.CreateBr(next);
        builder.SetInsertPoint(next);
        auto* current = builder.CreatePHI(builder.getPtrTy(), 2);
        current->addIncoming(drop->getArg(0), start);
        builder.CreateCondBr(builder.CreateIsNull(current), done, body);
        builder.SetInsertPoint(body);
        const auto payload = tir.types.get(box).parameters.front();
        auto* contents = builder.CreateLoad(type(payload), current);
        auto free = module.getOrInsertFunction("__taipan_alloc_free", signature);
        builder.CreateCall(free, {current});
        llvm::Value* tail = nullptr;
        // The inactive payloads of tagged values are zero-initialized.
        // Loop over one self edge to drop long linked lists in constant stack.
        auto destroy = [&](auto&& self, TypeId id, llvm::Value* value) -> void {
            if (!tir.types.is_resource(id)) return;
            if (id == box && !tail) { tail = value; return; }
            if (tir.types.owns_children(id)) {
                builder.CreateCall(box_drop(id), {value});
            } else if (tir.types.is_owned_storage(id)) {
                auto* data = id == tir.types.buffer() ? builder.CreateExtractValue(value, {0}) : value;
                auto* release = llvm::BasicBlock::Create(context, "release", drop);
                auto* resume = llvm::BasicBlock::Create(context, "resume", drop);
                builder.CreateCondBr(builder.CreateIsNotNull(data), release, resume);
                builder.SetInsertPoint(release);
                auto name = tir.types.is_vec(id) ? "__taipan_vec_free" :
                    tir.types.is_box(id) ? "__taipan_alloc_free" : "__taipan_buffer_free";
                builder.CreateCall(module.getOrInsertFunction(name, signature), {data});
                builder.CreateBr(resume);
                builder.SetInsertPoint(resume);
            } else {
                if (tir.types.is_buffer_array(id)) {
                    for (unsigned i = 0; i < *tir.types.get(id).array_length; ++i)
                        self(self, tir.types.buffer(), builder.CreateExtractValue(value, {i}));
                    return;
                }
                const auto& fields = tir.types.get(id).parameters;
                for (unsigned i = 0; i < fields.size(); ++i) if (tir.types.is_resource(fields[i]))
                    self(self, fields[i], builder.CreateExtractValue(value, {i + unsigned(tir.types.is_sum(id))}));
            }
        };
        destroy(destroy, payload, contents);
        if (tail) {
            current->addIncoming(tail, builder.GetInsertBlock());
            builder.CreateBr(next);
        } else builder.CreateBr(done);
        builder.SetInsertPoint(done);
        builder.CreateRetVoid();
        return drop;
    };

    incremental::Cache ir_cache;
    if (options.incremental && !options.incremental->ir_keys.empty())
        ir_cache.dir = incremental::cache_directory(options.incremental->freestanding);
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        if (function.foreign) continue;
        if (!ir_cache.dir.empty() && i < options.incremental->ir_keys.size()) {
            auto& key = options.incremental->ir_keys[i];
            if (!key.empty()) {
                key = incremental::digest(key, functions[i]->getName());
                for (const auto& value : function.values)
                    if (const auto* call = std::get_if<TirCall>(&value.kind))
                        key = incremental::digest(key, functions.at(call->function.value)->getName());
                if (incremental::restore_ir(*functions[i], ir_cache, key)) {
                    ++options.incremental->ir_hits;
                    key.clear();
                    continue;
                }
            }
        }
        // Each incremental unit owns its local helper definitions.
        if (options.incremental) box_drops.clear();
        const auto& memory = plan.functions[i];
        const auto& flow = flows[i];
        auto* target = functions.at(function.id.value);
        std::set<std::size_t> slice_roots;
        for (const auto& value : function.values) if (const auto* view = std::get_if<TirSlice>(&value.kind);
            view && tir.types.get(function.values[view->object.value].type).kind == TypeKind::Array)
            if (const auto root = memory.array_backings[view->object.value]) slice_roots.insert(*root);
        std::vector<llvm::BasicBlock*> blocks(function.blocks.size());
        blocks[function.entry.value] = llvm::BasicBlock::Create(context, "entry", target);
        for (const auto& block : function.blocks) {
            if (block.id != function.entry)
                blocks[block.id.value] = llvm::BasicBlock::Create(context,
                    "block" + std::to_string(block.id.value), target);
        }
        std::vector<llvm::Value*> values(function.values.size());
        std::vector<llvm::Value*> receiver_results(function.values.size());
        std::vector<llvm::Value*> parameters(function.places.size());
        std::vector<bool> needs_address(function.places.size());
        for (const auto& value : function.values)
            if (const auto* address = std::get_if<TirAddress>(&value.kind)) needs_address.at(address->place.value) = true;
        for (std::size_t j = 0; j < function.places.size(); ++j) {
            const auto& place = function.places[j];
            const auto expected = tir.types.is_resource(place.type) ? Placement::OwnedHeap
                : needs_address[j] ? Placement::Stack : Placement::Register;
            if (memory.places[j] != expected) {
                throw DiagnosticError(DiagnosticKind::Internal, "unsupported scalar placement", place.span);
            }
            if (place.parameter) {
                if (*place.parameter >= target->arg_size()) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR parameter", place.span);
                }
                parameters[j] = target->getArg(*place.parameter);
            }
        }
        builder.SetInsertPoint(blocks[function.entry.value]);
        // Only creation sites own a handle. Reads/bindings do not add owners.
        // Stable entry storage can be reused after an explicit or lexical join.
        std::vector<llvm::AllocaInst*> task_slots(function.values.size()), executor_slots(function.values.size());
        std::set<std::size_t> task_results;
        for (std::size_t j = 0; j < function.values.size(); ++j) {
            if (const auto* join = std::get_if<TirTaskJoin>(&function.values[j].kind);
                join && function.values[j].type != tir.types.void_type())
                task_results.insert(join->task.value);
            const bool task = std::holds_alternative<TirTaskCreate>(function.values[j].kind);
            if (!task && !std::holds_alternative<TirExecutorCreate>(function.values[j].kind)) continue;
            auto* slot = builder.CreateAlloca(builder.getPtrTy(), nullptr, task ? "task.handle" : "executor.handle");
            builder.CreateStore(llvm::ConstantPointerNull::get(builder.getPtrTy()), slot);
            (task ? task_slots : executor_slots)[j] = slot;
        }
        auto close_execution = [&](llvm::AllocaInst* slot, llvm::Value* handle, bool task) {
            builder.CreateStore(llvm::ConstantPointerNull::get(builder.getPtrTy()), slot);
            const auto routine = module.getOrInsertFunction(task ? "__taipan_task_join" : "__taipan_executor_destroy",
                llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
            return builder.CreateCall(routine, {handle});
        };
        auto release_execution = [&](llvm::AllocaInst* slot, bool task) {
            if (!slot) return;
            auto* handle = builder.CreateLoad(builder.getPtrTy(), slot);
            auto* release = llvm::BasicBlock::Create(context, task ? "task.join" : "executor.close", target);
            auto* next = llvm::BasicBlock::Create(context, "execution.next", target);
            builder.CreateCondBr(builder.CreateIsNotNull(handle), release, next);
            builder.SetInsertPoint(release);
            close_execution(slot, handle, task);
            builder.CreateBr(next);
            builder.SetInsertPoint(next);
        };
        std::vector<llvm::AllocaInst*> addressed(function.places.size());
        for (const auto& value : function.values)
            if (const auto* address = std::get_if<TirAddress>(&value.kind); address && !addressed.at(address->place.value)) {
                const auto index = address->place.value;
                addressed[index] = builder.CreateAlloca(type(function.places[index].type), nullptr, "addressed.value");
                if (parameters[index]) builder.CreateStore(parameters[index], addressed[index]);
            }
        struct BufferSlot {
            llvm::Value* value;
            llvm::AllocaInst* active;
            llvm::Type* type;
            TypeId source_type;
            std::size_t leaf_count;
        };
        struct ResourceLeaf { llvm::Value* data; llvm::Value* active; llvm::Value* heap; bool string; std::optional<TypeId> native{}; bool vec{}; std::optional<TypeId> box{}; std::optional<TypeId> lock{}; bool collection{}; };
        // Guards describe the active variant; inactive fields are initialized to zero.
        std::function<void(TypeId, llvm::Value*, llvm::Value*, std::vector<ResourceLeaf>&)> leaves;
        leaves = [&](TypeId id, llvm::Value* value, llvm::Value* active, std::vector<ResourceLeaf>& output) {
            if (!tir.types.is_resource(id)) return;
            if (tir.types.is_collection(id)) {
                output.push_back({value, active, builder.getTrue(), false, {}, false, {}, {}, true});
                return;
            }
            if (tir.types.is_vec(id) || tir.types.is_box(id) || tir.types.is_lock(id)) {
                output.push_back({value, active, builder.getTrue(), false, {}, tir.types.is_vec(id), tir.types.is_box(id) ? std::optional{id} : std::nullopt, tir.types.is_lock(id) ? std::optional{id} : std::nullopt});
                return;
            }
            if (id == tir.types.string() || id == tir.types.buffer()) {
                output.push_back({builder.CreateExtractValue(value, {0}), active,
                    id == tir.types.string() ? builder.CreateExtractValue(value, {2}) : builder.getTrue(), id == tir.types.string()});
                return;
            }
            const auto& source = tir.types.get(id);
            if (source.resource) {
                output.push_back({value, active, builder.getTrue(), false, id});
                return;
            }
            if (tir.types.is_buffer_array(id)) {
                for (unsigned i = 0; i < *source.array_length; ++i)
                    leaves(tir.types.buffer(), builder.CreateExtractValue(value, {i}), active, output);
                return;
            }
            if (source.kind == TypeKind::Struct) {
                for (std::size_t i = 0; i < source.parameters.size(); ++i)
                    leaves(source.parameters[i], builder.CreateExtractValue(value, {static_cast<unsigned>(i)}), active, output);
                return;
            }
            auto* tag = builder.CreateExtractValue(value, {0});
            std::uint32_t offset = 0;
            for (std::uint32_t variant = 0; variant < source.variant_sizes.size(); ++variant) {
                auto* guard = builder.CreateAnd(active, builder.CreateICmpEQ(tag, builder.getInt32(variant)));
                for (std::uint32_t field = 0; field < source.variant_sizes[variant]; ++field, ++offset)
                    if (tir.types.is_resource(source.parameters[offset]))
                        leaves(source.parameters[offset], builder.CreateExtractValue(value, {1 + offset}), guard, output);
            }
        };
        std::vector<BufferSlot> buffer_slots;
        std::vector<std::optional<std::size_t>> place_slots(function.places.size()), value_slots(function.values.size());
        std::vector<ResourceLeaf> borrowed_inputs;
        const auto leaf_count = [&](auto&& self, TypeId id) -> std::size_t {
            if (!tir.types.is_resource(id)) return 0;
            const auto& source = tir.types.get(id);
            if (tir.types.is_storage(id) || id == tir.types.string() || source.resource) return 1;
            if (tir.types.is_buffer_array(id)) return *source.array_length;
            std::size_t count = 0;
            for (const auto field : source.parameters) count += self(self, field);
            return count;
        };
        auto add_slot = [&](TypeId id, llvm::Value* storage = nullptr, llvm::Value* initial = nullptr) {
            const auto index = buffer_slots.size();
            BufferSlot slot{storage ? storage : builder.CreateAlloca(type(id), nullptr, "resource.handle"),
                            builder.CreateAlloca(builder.getInt1Ty(), nullptr, "resource.active"), type(id), id,
                            memory.buffer_lifetime ? leaf_count(leaf_count, id) : 0};
            // Initialize once. ASan can hoist parameter spills before a
            // preceding zero store when instrumenting unoptimized LLVM IR.
            builder.CreateStore(initial ? initial : llvm::Constant::getNullValue(slot.type), slot.value);
            builder.CreateStore(builder.getInt1(initial != nullptr), slot.active);
            buffer_slots.push_back(slot);
            return index;
        };
        for (std::size_t j = 0; j < function.places.size(); ++j)
            if (tir.types.is_resource(function.places[j].type)) {
                place_slots[j] = add_slot(function.places[j].type, nullptr, parameters[j]);
                if (parameters[j]) leaves(function.places[j].type, parameters[j], builder.getTrue(), borrowed_inputs);
            }
        for (std::size_t j = 0; j < function.values.size(); ++j)
            if (tir.types.is_resource(function.values[j].type)) value_slots[j] = add_slot(function.values[j].type);
        // The runtime borrows this frame until join. Register its managed
        // fields directly so a parent rebind or temporary drop sees the loan.
        // Initialize guards in entry even when submission is conditional.
        struct TaskFrame {
            llvm::StructType* type;
            llvm::AllocaInst* storage;
            std::vector<std::size_t> captures;
            std::optional<unsigned> result;
        };
        std::map<std::size_t, TaskFrame> task_frames;
        for (std::size_t j = 0; j < function.values.size(); ++j) {
            const auto* task = std::get_if<TirTaskCreate>(&function.values[j].kind);
            if (!task) continue;
            std::vector<llvm::Type*> fields;
            for (const auto argument : task->arguments) fields.push_back(type(function.values.at(argument.value).type));
            auto& frame = task_frames[j];
            // Only explicitly joined scalar tasks need a result cell. The
            // caller owns the frame even after the runtime frees its handle.
            if (task_results.contains(j)) {
                frame.result = static_cast<unsigned>(fields.size());
                fields.push_back(functions.at(task->function.value)->getReturnType());
            }
            frame.type = llvm::StructType::get(context, fields);
            frame.storage = builder.CreateAlloca(frame.type, nullptr, "task.arguments");
            for (unsigned k = 0; k < task->arguments.size(); ++k) {
                const auto argument = function.values.at(task->arguments[k].value).type;
                if (!tir.types.is_resource(argument)) continue;
                frame.captures.push_back(add_slot(argument, builder.CreateStructGEP(frame.type, frame.storage, k)));
            }
        }
        if (memory.buffer_lifetime && memory.buffer_lifetime->slots != buffer_slots.size())
            throw DiagnosticError(DiagnosticKind::Internal, "physical resource carrier count changed in LLVM lowering", {});
        const auto release_leaf = [&](const ResourceLeaf& leaf) {
            if (leaf.box && tir.types.owns_children(*leaf.box)) {
                builder.CreateCall(box_drop(*leaf.box), {leaf.data});
            } else if (leaf.native) {
                builder.CreateCall(functions.at(tir.types.get(*leaf.native).releaser->value), {leaf.data});
            } else {
                if (leaf.lock) {
                    const auto payload = tir.types.get(*leaf.lock).parameters.front();
                    if (tir.types.is_storage(payload)) {
                        // Last lock owner, after all borrowers have joined. The
                        // payload is a single handle (Buffer also has a size).
                        auto* ptr = builder.getPtrTy();
                        auto data = module.getOrInsertFunction("__taipan_sync_data",
                            llvm::FunctionType::get(ptr, {ptr}, false));
                        llvm::Value* child = builder.CreateLoad(type(payload), builder.CreateCall(data, {leaf.data}));
                        if (payload == tir.types.buffer()) child = builder.CreateExtractValue(child, {0});
                        auto release = module.getOrInsertFunction(tir.types.is_vec(payload) ? "__taipan_vec_free" :
                            tir.types.is_box(payload) ? "__taipan_alloc_free" : "__taipan_buffer_free",
                            llvm::FunctionType::get(builder.getVoidTy(), {ptr}, false));
                        builder.CreateCall(release, {child});
                    }
                }
                const auto runtime = module.getOrInsertFunction(leaf.lock ? "__taipan_sync_free" :
                    leaf.box ? "__taipan_alloc_free" :
                    leaf.collection ? "__taipan_collection_free" :
                    leaf.vec ? "__taipan_vec_free" :
                    leaf.string ? "__taipan_str_free" : "__taipan_buffer_free",
                    llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
                builder.CreateCall(runtime, {leaf.data});
            }
        };
        const managed::BoxPlan empty_boxes;
        const auto& boxes = memory.managed_identity ? memory.managed_identity->boxes : empty_boxes;
        // Logical paths omit the tag. Convert each component separately,
        // including projections through nested Optional and Result values.
        auto field_path = [&](TypeId id, const managed::Path& path) {
            std::vector<unsigned> indices;
            for (auto field : path) {
                indices.push_back(field + unsigned(tir.types.is_sum(id)));
                id = tir.types.get(id).parameters.at(tir.types.is_buffer_array(id) ? 0 : field);
            }
            return indices;
        };
        // A native handle can legally be all zeroes. Track drop permission
        // independently of its bits, only for leaves affected by the plan.
        auto same_native = [&](TypeId kind, llvm::Value* left, llvm::Value* right) {
            llvm::Value* same = builder.getTrue();
            const auto& fields = tir.types.get(kind).parameters;
            for (std::size_t k = 0; k < fields.size(); ++k) {
                auto* a = builder.CreateExtractValue(left, {static_cast<unsigned>(k)});
                auto* b = builder.CreateExtractValue(right, {static_cast<unsigned>(k)});
                if (tir.types.is_float(fields[k])) {
                    auto* bits = fields[k] == tir.types.f32() ? builder.getInt32Ty() : builder.getInt64Ty();
                    a = builder.CreateBitCast(a, bits); b = builder.CreateBitCast(b, bits);
                }
                same = builder.CreateAnd(same, builder.CreateICmpEQ(a, b));
            }
            return same;
        };
        auto leaf_index = [&](TypeId id, const managed::Path& path) {
            std::size_t index = 0;
            for (auto field : path) {
                const auto& fields = tir.types.get(id).parameters;
                for (unsigned j = 0; j < field; ++j) index += leaf_count(leaf_count, fields.at(j));
                id = fields.at(field);
            }
            return index;
        };
        // A null flag denotes a permanent loan. Other flags reset on rebind.
        std::map<std::size_t, std::map<std::size_t, llvm::AllocaInst*>> native_flags;
        for (const auto& [site, moves] : boxes.moves) {
            const auto op = std::get<TirBuiltinCall>(function.values[site].kind).builtin;
            if (storage_action(op) != StorageAction::StoreElement) continue;
            for (const auto& [path, refs] : moves) for (const auto& ref : refs) {
                const auto slot = (ref.value ? value_slots : place_slots).at(ref.index).value();
                // A moved Vec has an ordinary nullable handle, even when
                // its own elements contain opaque native resources.
                auto kind = buffer_slots[slot].source_type;
                for (auto field : ref.path) kind = tir.types.get(kind).parameters.at(field);
                if (!tir.types.get(kind).resource) continue;
                auto& flag = native_flags[slot][leaf_index(buffer_slots[slot].source_type, ref.path)];
                if (flag) continue;
                flag = builder.CreateAlloca(builder.getInt1Ty(), nullptr, "native.owned");
                builder.CreateStore(builder.getTrue(), flag);
            }
        }
        std::map<std::size_t, std::vector<managed::Path>> loans;
        for (const auto& ref : boxes.borrowed) {
            const auto slot = (ref.value ? value_slots : place_slots).at(ref.index);
            if (!slot) continue;
            auto id = buffer_slots[*slot].source_type;
            for (auto field : ref.path)
                id = tir.types.get(id).parameters.at(tir.types.is_buffer_array(id) ? 0 : field);
            if (tir.types.get(id).resource)
                native_flags[*slot][leaf_index(buffer_slots[*slot].source_type, ref.path)] = nullptr;
            else loans[*slot].push_back(ref.path);
        }
        // A Task frame receives the same read-only child descriptor as
        // its argument. Its owner stays pinned, so joining cannot free it.
        for (const auto& [site, frame] : task_frames) {
            const auto& task = std::get<TirTaskCreate>(function.values[site].kind);
            std::size_t capture = 0;
            for (auto arg : task.arguments) {
                if (!tir.types.is_resource(function.values[arg.value].type)) continue;
                const auto source = value_slots[arg.value].value();
                if (const auto it = loans.find(source); it != loans.end())
                    loans[frame.captures.at(capture)] = it->second;
                ++capture;
            }
        }
        // Borrowed leaves never participate in release or retention. Erase
        // them only from the cleanup projection, never the program value.
        auto cleanup_value = [&](std::size_t index) {
            const auto& slot = buffer_slots[index];
            llvm::Value* projected = builder.CreateLoad(slot.type, slot.value);
            if (auto it = loans.find(index); it != loans.end()) for (const auto& path : it->second) {
                if (path.empty()) return static_cast<llvm::Value*>(llvm::Constant::getNullValue(slot.type));
                const auto indices = field_path(slot.source_type, path);
                auto* field = llvm::ExtractValueInst::getIndexedType(slot.type, indices);
                projected = builder.CreateInsertValue(projected, llvm::Constant::getNullValue(field), indices);
            }
            return projected;
        };
        auto slot_leaves = [&](std::size_t index, llvm::Value* active, std::vector<ResourceLeaf>& output) {
            const auto start = output.size();
            leaves(buffer_slots[index].source_type, cleanup_value(index), active, output);
            if (auto it = native_flags.find(index); it != native_flags.end())
                for (const auto& [offset, flag] : it->second) {
                    auto& leaf = output.at(start + offset);
                    leaf.active = flag ? builder.CreateAnd(leaf.active, builder.CreateLoad(builder.getInt1Ty(), flag))
                                       : builder.getFalse();
                }
        };
        using Releases = std::span<const BufferDrop>;
        auto discard_slot = [&](std::size_t index, const std::vector<ResourceLeaf>& retained, Releases actions,
                                llvm::Value* replacement = nullptr) {
            const auto& slot = buffer_slots[index];
            if (!actions.empty() && std::all_of(actions.begin(), actions.end(),
                    [](const auto& drop) { return drop.action == BufferRelease::Skip; })) {
                builder.CreateStore(builder.getFalse(), slot.active);
                return;
            }
            const bool guarded = actions.empty() || std::any_of(actions.begin(), actions.end(),
                [](const auto& drop) { return drop.action == BufferRelease::Guarded; });
            const auto conjunction = [&](llvm::Value* a, llvm::Value* b) { return builder.CreateAnd(a, b); };
            const auto negation = [&](llvm::Value* a) { return builder.CreateNot(a); };
            std::vector<ResourceLeaf> owned;
            llvm::Value* active = builder.getTrue();
            if (guarded) active = builder.CreateLoad(builder.getInt1Ty(), slot.active);
            slot_leaves(index, active, owned);
            if (!actions.empty() && actions.size() != owned.size())
                throw DiagnosticError(DiagnosticKind::Internal, "physical resource field count changed in LLVM lowering", {});
            builder.CreateStore(builder.getFalse(), slot.active);
            std::vector<ResourceLeaf> others;
            if (guarded) {
                others = borrowed_inputs;
                others.insert(others.end(), retained.begin(), retained.end());
                if (replacement) leaves(slot.source_type, replacement, builder.getTrue(), others);
                for (std::size_t j = 0; j < buffer_slots.size(); ++j) {
                    if (j == index) continue;
                    const auto& other = buffer_slots[j];
                    slot_leaves(j, builder.CreateLoad(builder.getInt1Ty(), other.active), others);
                }
            }
            for (std::size_t i = 0; i < owned.size(); ++i) {
                const auto& leaf = owned[i];
                const auto action = actions.empty() ? BufferRelease::Guarded : actions[i].action;
                if (action == BufferRelease::Skip) continue;
                if (action == BufferRelease::Direct) {
                    if (leaf.string)
                        throw DiagnosticError(DiagnosticKind::Internal, "unconditional string release in LLVM lowering", {});
                    release_leaf(leaf);
                    continue;
                }
                llvm::Value* release = taipan::release::candidate(leaf.active, leaf.heap, conjunction);
                // A transferred field can leave its siblings active. Null is
                // never a valid Buffer, Box or Vec allocation, even at size 0.
                if (memory.managed_identity && (!memory.managed_identity->lock_transfers.empty() || !boxes.moves.empty() || !loans.empty())
                        && !leaf.string && !leaf.lock && !leaf.native)
                    release = conjunction(release, builder.CreateIsNotNull(leaf.data));
                auto retain = [&](const ResourceLeaf& other) {
                    if (leaf.native != other.native || leaf.vec != other.vec || leaf.collection != other.collection || leaf.box != other.box || leaf.lock != other.lock) return;
                    auto* same = leaf.native ? same_native(*leaf.native, leaf.data, other.data)
                                             : builder.CreateICmpEQ(leaf.data, other.data);
                    release = taipan::release::exclude_alias(release, other.active, same, conjunction, negation);
                };
                for (const auto& other : others) retain(other);
                // Later fields still retain aliases, even if their own release is static.
                for (std::size_t j = i + 1; j < owned.size(); ++j) retain(owned[j]);
                auto* drop = llvm::BasicBlock::Create(context, "resource.drop", target);
                auto* next = llvm::BasicBlock::Create(context, "resource.next", target);
                builder.CreateCondBr(release, drop, next);
                builder.SetInsertPoint(drop);
                release_leaf(leaf);
                builder.CreateBr(next);
                builder.SetInsertPoint(next);
            }
        };
        auto store_slot = [&](std::size_t index, llvm::Value* value, Releases actions) {
            discard_slot(index, {}, actions, value);
            if (auto it = native_flags.find(index); it != native_flags.end())
                for (const auto& [offset, flag] : it->second)
                    if (flag) builder.CreateStore(builder.getTrue(), flag);
            builder.CreateStore(value, buffer_slots[index].value);
            builder.CreateStore(builder.getTrue(), buffer_slots[index].active);
        };
        // Only the carriers named in the certificate relinquish storage.
        // Branches may leave a different allocation in the same slot.
        auto relinquish = [&](TypeId kind, llvm::Value* payload, const std::vector<managed::Carrier>& candidates) {
            auto identity = [&](llvm::Value* v) {
                return kind == tir.types.buffer() ? builder.CreateExtractValue(v, {0}) : v;
            };
            auto* moved = identity(payload);
            for (const auto& ref : candidates) {
                const auto index = (ref.value ? value_slots : place_slots).at(ref.index).value();
                const auto& slot = buffer_slots.at(index);
                const auto path = field_path(slot.source_type, ref.path);
                auto* current = builder.CreateLoad(slot.type, slot.value);
                llvm::Value* field = path.empty() ? current : builder.CreateExtractValue(current, path);
                if (tir.types.get(kind).resource) {
                    auto* flag = native_flags.at(index).at(leaf_index(slot.source_type, ref.path));
                    auto* keep = builder.CreateNot(same_native(kind, field, moved));
                    builder.CreateStore(builder.CreateAnd(builder.CreateLoad(builder.getInt1Ty(), flag), keep), flag);
                    continue;
                }
                auto* same = builder.CreateICmpEQ(identity(field), moved);
                if (path.empty()) {
                    auto* active = builder.CreateLoad(builder.getInt1Ty(), slot.active);
                    builder.CreateStore(builder.CreateAnd(active, builder.CreateNot(same)), slot.active);
                } else {
                    auto* empty = llvm::Constant::getNullValue(field->getType());
                    auto* replacement = builder.CreateSelect(same, empty, field);
                    builder.CreateStore(builder.CreateInsertValue(current, replacement, path), slot.value);
                }
            }
        };
        auto transfer_to_lock = [&](ValueId site, ValueId arg, llvm::Value* payload) {
            relinquish(function.values[arg.value].type, payload, memory.managed_identity->lock_transfers.at(site.value));
        };
        auto transfer_payload = [&](ValueId site, ValueId arg, llvm::Value* payload) {
            const auto type = function.values[arg.value].type;
            for (const auto& [path, candidates] : boxes.moves.at(site.value)) {
                auto kind = type;
                for (auto field : path) kind = tir.types.get(kind).parameters.at(tir.types.is_buffer_array(kind) ? 0 : field);
                auto* child = path.empty() ? payload : builder.CreateExtractValue(payload, field_path(type, path));
                relinquish(kind, child, candidates);
            }
        };
        auto definition = [&](ValueId id, Span span) {
            auto* value = values.at(id.value);
            if (!value) throw DiagnosticError(DiagnosticKind::Internal, "missing TIR value definition", span);
            return value;
        };
        auto array_index = [&](ValueId object, ValueId index, Span span) -> llvm::Value* {
            const auto array = function.values.at(object.value).type;
            const auto source = function.values.at(index.value).type;
            auto* operand = definition(index, span);
            const auto length = *tir.types.get(array).array_length;
            if (const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(operand)) {
                std::uint64_t normalized;
                if (taipan_array_index(constant->getZExtValue(), tir.types.integer_width(source), tir.types.integer_signed(source), length, &normalized))
                    return builder.getInt64(normalized);
            }
            const auto runtime = module.getOrInsertFunction("__taipan_array_index", llvm::FunctionType::get(builder.getInt64Ty(),
                {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
            return builder.CreateCall(runtime, {integer64(operand, source), builder.getInt32(tir.types.integer_width(source)),
                builder.getInt32(tir.types.integer_signed(source)), builder.getInt64(length), builder.getInt64(span.start)});
        };
        std::map<std::size_t, llvm::Value*> array_storage;
        auto materialize_array = [&](ValueId id, Span span, bool at_definition = false) -> llvm::Value* {
            const auto root = memory.array_backings.at(id.value).value_or(id.value);
            if (const auto found = array_storage.find(root); found != array_storage.end()) return found->second;
            auto* object = root < function.values.size() ? definition(ValueId{static_cast<std::uint32_t>(root)}, span)
                : target->getArg(root - function.values.size());
            if (object->getType() != type(function.values[id.value].type))
                throw DiagnosticError(DiagnosticKind::Internal, "array backing type does not match its logical version", span);
            llvm::Value* storage;
            if (auto* constant = llvm::dyn_cast<llvm::Constant>(object)) {
                storage = constant_array(constant);
            } else {
                llvm::IRBuilder<> allocation(&target->getEntryBlock(), target->getEntryBlock().begin());
                storage = allocation.CreateAlloca(object->getType(), nullptr, "array.read");
                llvm::IRBuilder<> initialization(context);
                if (at_definition) initialization.SetInsertPoint(builder.GetInsertBlock(), builder.GetInsertPoint());
                else if (auto* instruction = llvm::dyn_cast<llvm::Instruction>(object)) {
                    if (llvm::isa<llvm::PHINode>(instruction)) initialization.SetInsertPoint(instruction->getParent(), instruction->getParent()->getFirstNonPHIIt());
                    else initialization.SetInsertPoint(instruction->getParent(), std::next(instruction->getIterator()));
                } else initialization.SetInsertPoint(&target->getEntryBlock(), std::next(llvm::cast<llvm::Instruction>(storage)->getIterator()));
                initialization.CreateStore(object, storage);
            }
            array_storage.emplace(root, storage);
            return storage;
        };
        std::vector<std::vector<llvm::Value*>> outgoing(function.blocks.size());
        std::vector<llvm::BasicBlock*> exits(function.blocks.size());
        struct PendingPhi {
            llvm::PHINode* phi;
            BlockId block;
            std::size_t place;
        };
        std::vector<PendingPhi> pending_phis;
        std::vector<llvm::PHINode*> phis;
        for (const auto block_id : flow.order) {
            builder.SetInsertPoint(blocks[block_id.value]);
            std::size_t next_release = 0;
            const auto release_actions = [&](std::size_t slot) -> Releases {
                if (!memory.buffer_lifetime) return {};
                const Releases drops = memory.buffer_lifetime->drops.at(block_id.value);
                const auto count = buffer_slots.at(slot).leaf_count;
                if (!count || count > drops.size() - next_release)
                    throw DiagnosticError(DiagnosticKind::Internal, "physical resource releases missing in LLVM lowering", {});
                const auto actions = drops.subspan(next_release, count);
                for (std::size_t i = 0; i < count; ++i)
                    if (actions[i].slot != slot || actions[i].leaf != i)
                        throw DiagnosticError(DiagnosticKind::Internal, "physical resource release order changed in LLVM lowering", {});
                next_release += count;
                return actions;
            };
            auto places = parameters;
            if (block_id != function.entry) {
                const auto& predecessors = flow.predecessors[block_id.value];
                places.assign(function.places.size(), nullptr);
                for (std::size_t j = 0; j < places.size(); ++j) {
                    if (place_slots[j] || addressed[j]) continue;
                    if (!memory.initialized_in[block_id.value][j]) continue;
                    bool complete = true;
                    bool same = true;
                    for (const auto predecessor : predecessors) {
                        if (outgoing[predecessor.value].empty()) {
                            complete = false;
                            continue;
                        }
                        auto* incoming = outgoing[predecessor.value][j];
                        if (!incoming)
                            throw DiagnosticError(DiagnosticKind::Internal, "missing TIR place definition", function.places[j].span);
                        if (!places[j]) places[j] = incoming;
                        else same &= incoming == places[j];
                    }
                    if (!complete || !same) {
                        auto* phi = builder.CreatePHI(type(function.places[j].type), predecessors.size());
                        pending_phis.push_back({phi, block_id, j});
                        phis.push_back(phi);
                        places[j] = phi;
                    }
                }
            }
            const auto& cleanups = memory.cleanups.at(block_id.value);
            std::size_t next_cleanup = 0;
            auto cleanup_before = [&](std::size_t position, const std::vector<ResourceLeaf>& retained) {
                while (next_cleanup < cleanups.size() && cleanups[next_cleanup].before_instruction == position) {
                    const auto& cleanup = cleanups[next_cleanup++];
                    for (const auto id : cleanup.tasks) {
                        release_execution(task_slots.at(id.value), true);
                        for (const auto slot : task_frames.at(id.value).captures)
                            discard_slot(slot, retained, release_actions(slot));
                    }
                    for (const auto id : cleanup.values) {
                        if (boxes.pins.contains(id.value)) continue; // Retain owner until frame cleanup.
                        const auto slot = *value_slots.at(id.value);
                        discard_slot(slot, retained, release_actions(slot));
                    }
                    for (const auto id : cleanup.places) {
                        const auto slot = *place_slots.at(id.value);
                        discard_slot(slot, retained, release_actions(slot));
                    }
                    for (const auto id : cleanup.executors) release_execution(executor_slots.at(id.value), false);
                }
            };
            const auto& instructions = function.blocks[block_id.value].instructions;
            for (std::size_t instruction_index = 0; instruction_index < instructions.size(); ++instruction_index) {
                cleanup_before(instruction_index, {});
                const auto& instruction = instructions[instruction_index];
                if (const auto* store = std::get_if<TirStore>(&instruction)) {
                    builder.CreateStore(definition(store->value, store->span), definition(store->pointer, store->span));
                    continue;
                }
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    auto* value = definition(assign->value, function.places.at(assign->place.value).span);
                    if (place_slots.at(assign->place.value)) {
                        const auto slot = *place_slots[assign->place.value];
                        store_slot(slot, value, release_actions(slot));
                    }
                    if (addressed.at(assign->place.value)) builder.CreateStore(value, addressed[assign->place.value]);
                    places.at(assign->place.value) = value;
                    continue;
                }
                const auto id = std::get<ValueId>(instruction);
                const auto& value = function.values.at(id.value);
                llvm::Value* emitted;
                if (const auto* executor = std::get_if<TirExecutorCreate>(&value.kind)) {
                    if (cross) require_cross_runtime("__taipan_executor_create", value.span);
                    const auto create = module.getOrInsertFunction("__taipan_executor_create",
                        llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt32Ty(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
                    emitted = builder.CreateCall(create, {builder.getInt32(static_cast<unsigned>(executor->mode)),
                        executor->workers ? definition(*executor->workers, value.span) : builder.getInt64(0), builder.getInt64(value.span.start)});
                    builder.CreateStore(emitted, executor_slots.at(id.value));
                } else if (const auto* task = std::get_if<TirTaskCreate>(&value.kind)) {
                    const auto& frame = task_frames.at(id.value);
                    for (unsigned j = 0; j < task->arguments.size(); ++j)
                        builder.CreateStore(definition(task->arguments[j], value.span), builder.CreateStructGEP(frame.type, frame.storage, j));
                    // Execution lifetime replay requires the previous iteration
                    // to join before this site can be submitted again.
                    for (const auto slot : frame.captures)
                        builder.CreateStore(builder.getTrue(), buffer_slots[slot].active);
                    auto* callback = llvm::Function::Create(
                        llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false),
                        llvm::Function::InternalLinkage, "__taipan_task_entry." + std::to_string(function.id.value) + "." + std::to_string(id.value), module);
                    llvm::IRBuilder<> resume(llvm::BasicBlock::Create(context, "entry", callback));
                    std::vector<llvm::Value*> arguments;
                    for (unsigned j = 0; j < task->arguments.size(); ++j)
                        arguments.push_back(resume.CreateLoad(frame.type->getElementType(j),
                            resume.CreateStructGEP(frame.type, callback->getArg(0), j)));
                    auto* result = resume.CreateCall(functions.at(task->function.value), arguments);
                    if (frame.result)
                        resume.CreateStore(result, resume.CreateStructGEP(frame.type, callback->getArg(0), *frame.result));
                    resume.CreateRetVoid();
                    const auto submit = module.getOrInsertFunction("__taipan_task_start",
                        llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy(), builder.getPtrTy(), builder.getPtrTy(), builder.getInt64Ty()}, false));
                    emitted = builder.CreateCall(submit, {definition(task->executor, value.span), callback, frame.storage, builder.getInt64(value.span.start)});
                    builder.CreateStore(emitted, task_slots.at(id.value));
                } else if (const auto* join = std::get_if<TirTaskJoin>(&value.kind)) {
                    // Execution replay requires an active handle here. Clearing
                    // the slot makes the later lexical join a guarded no-op.
                    const auto site = join->task.value;
                    auto* slot = task_slots.at(site);
                    emitted = close_execution(slot, builder.CreateLoad(builder.getPtrTy(), slot), true);
                    const auto& frame = task_frames.at(site);
                    if (frame.result)
                        emitted = builder.CreateLoad(type(value.type),
                            builder.CreateStructGEP(frame.type, frame.storage, *frame.result), "task.result");
                    for (const auto capture : frame.captures) discard_slot(capture, {}, release_actions(capture));
                } else if (const auto* address = std::get_if<TirAddress>(&value.kind)) {
                    emitted = addressed.at(address->place.value);
                    auto element = function.places.at(address->place.value).type;
                    for (const auto field : address->fields) {
                        emitted = builder.CreateStructGEP(type(element), emitted, field);
                        element = tir.types.get(element).parameters.at(field);
                    }
                } else if (const auto* load = std::get_if<TirLoad>(&value.kind)) {
                    emitted = builder.CreateLoad(type(value.type), definition(load->pointer, value.span));
                } else if (const auto* array = std::get_if<TirArray>(&value.kind)) {
                    emitted = llvm::Constant::getNullValue(type(value.type));
                    for (unsigned j = 0; j < array->elements.size(); ++j)
                        emitted = builder.CreateInsertValue(emitted, definition(array->elements[j], value.span), {j});
                } else if (const auto* index = std::get_if<TirArrayIndex>(&value.kind)) {
                    auto* position = array_index(index->object, index->index, value.span);
                    auto* object = definition(index->object, value.span);
                    if (const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(position); constant && constant->getZExtValue() <= UINT32_MAX) {
                        emitted = builder.CreateExtractValue(object, {static_cast<unsigned>(constant->getZExtValue())});
                    } else {
                        auto* storage = materialize_array(index->object, value.span);
                        auto* element = builder.CreateInBoundsGEP(object->getType(), storage, {builder.getInt64(0), position});
                        emitted = builder.CreateLoad(type(value.type), element);
                    }
                } else if (const auto* update = std::get_if<TirArrayUpdate>(&value.kind)) {
                    auto* position = array_index(update->object, update->index, value.span);
                    auto* object = definition(update->object, value.span);
                    auto* replacement = definition(update->value, value.span);
                    if (const auto* constant = llvm::dyn_cast<llvm::ConstantInt>(position); constant && constant->getZExtValue() <= UINT32_MAX) {
                        emitted = builder.CreateInsertValue(object, replacement, {static_cast<unsigned>(constant->getZExtValue())});
                    } else {
                        llvm::IRBuilder<> allocation(&target->getEntryBlock(), target->getEntryBlock().begin());
                        auto* storage = allocation.CreateAlloca(object->getType(), nullptr, "array.update");
                        builder.CreateStore(object, storage);
                        auto* element = builder.CreateInBoundsGEP(object->getType(), storage, {builder.getInt64(0), position});
                        builder.CreateStore(replacement, element);
                        emitted = builder.CreateLoad(object->getType(), storage);
                        if (memory.array_backings[id.value] == std::optional<std::size_t>{id.value})
                            array_storage.emplace(id.value, storage);
                    }
                } else if (const auto* slice = std::get_if<TirSlice>(&value.kind)) {
                    auto* source = definition(slice->object, value.span);
                    const auto source_type = function.values[slice->object.value].type;
                    llvm::Value *data, *length, *stride;
                    if (tir.types.get(source_type).kind == TypeKind::Array) {
                        llvm::Value* storage;
                        if (memory.array_backings[slice->object.value]) storage = materialize_array(slice->object, value.span);
                        else if (auto* constant = llvm::dyn_cast<llvm::Constant>(source)) storage = constant_array(constant);
                        else {
                            llvm::IRBuilder<> allocation(&target->getEntryBlock(), target->getEntryBlock().begin());
                            storage = allocation.CreateAlloca(source->getType(), nullptr, "slice.backing");
                            builder.CreateStore(source, storage);
                        }
                        data = builder.CreateInBoundsGEP(source->getType(), storage, {builder.getInt64(0), builder.getInt64(0)});
                        length = builder.getInt64(*tir.types.get(source_type).array_length);
                        stride = builder.getInt64(1);
                    } else if (source_type == tir.types.buffer()) {
                        data = builder.CreateExtractValue(source, 0);
                        length = builder.CreateExtractValue(source, 1);
                        stride = builder.getInt64(1);
                    } else if (tir.types.is_vec(source_type)) {
                        for (const auto index : slice->indices) {
                            const auto index_type = function.values[index.value].type;
                            auto* bits = integer64(definition(index, value.span), index_type);
                            auto* slot = vector_slot(builder, module, tir.types, source, index_type, bits);
                            source = builder.CreateLoad(builder.getPtrTy(), slot);
                        }
                        const auto storage = module.getOrInsertFunction("__taipan_vec_data",
                            llvm::FunctionType::get(builder.getPtrTy(), {builder.getPtrTy()}, false));
                        const auto size = module.getOrInsertFunction("__taipan_vec_length",
                            llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
                        data = builder.CreateCall(storage, {source});
                        length = builder.CreateCall(size, {source});
                        stride = builder.getInt64(1);
                    } else {
                        data = builder.CreateExtractValue(source, {0});
                        length = builder.CreateExtractValue(source, {1});
                        stride = builder.CreateExtractValue(source, {2});
                    }
                    llvm::IRBuilder<> allocation(&target->getEntryBlock(), target->getEntryBlock().begin());
                    auto* bounds = allocation.CreateAlloca(slice_bounds_type, nullptr, "slice.bounds");
                    const auto runtime = module.getOrInsertFunction("__taipan_slice_normalize", llvm::FunctionType::get(builder.getVoidTy(),
                        {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
                    builder.CreateCall(runtime, {bounds, length,
                        slice->start ? definition(*slice->start, value.span) : builder.getInt64(0),
                        slice->stop ? definition(*slice->stop, value.span) : builder.getInt64(0),
                        slice->step ? definition(*slice->step, value.span) : builder.getInt64(1),
                        builder.getInt32((slice->start ? 1 : 0) | (slice->stop ? 2 : 0)), builder.getInt64(value.span.start)});
                    auto* normalized = builder.CreateLoad(slice_bounds_type, bounds);
                    auto* start = builder.CreateExtractValue(normalized, {0});
                    auto* count = builder.CreateExtractValue(normalized, {1});
                    auto* step = builder.CreateExtractValue(normalized, {2});
                    const auto element = tir.types.get(value.type).parameters.front();
                    auto* storage_type = vector_storage_type(builder, tir.types, element, type(element));
                    auto* pointer = builder.CreateGEP(storage_type, data, builder.CreateMul(start, stride));
                    emitted = llvm::UndefValue::get(slice_type);
                    emitted = builder.CreateInsertValue(emitted, pointer, {0});
                    emitted = builder.CreateInsertValue(emitted, count, {1});
                    emitted = builder.CreateInsertValue(emitted, builder.CreateMul(step, stride), {2});
                } else if (const auto* index = std::get_if<TirSliceIndex>(&value.kind)) {
                    auto* source = definition(index->object, value.span);
                    const auto index_type = function.values[index->index.value].type;
                    auto* operand = integer64(definition(index->index, value.span), index_type);
                    const auto runtime = module.getOrInsertFunction("__taipan_slice_index", llvm::FunctionType::get(builder.getInt64Ty(),
                        {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt32Ty(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
                    auto* position = builder.CreateCall(runtime, {operand, builder.getInt32(tir.types.integer_width(index_type)), builder.getInt32(tir.types.integer_signed(index_type)),
                        builder.CreateExtractValue(source, {1}), builder.getInt64(value.span.start)});
                    auto* offset = builder.CreateMul(position, builder.CreateExtractValue(source, {2}));
                    auto* storage_type = vector_storage_type(builder, tir.types, value.type, type(value.type));
                    auto* pointer = builder.CreateInBoundsGEP(storage_type, builder.CreateExtractValue(source, {0}), offset);
                    emitted = load_vector_element(builder, module, tir.types, value.type, type, pointer, false);
                } else if (const auto* integer = std::get_if<TirInteger>(&value.kind)) {
                    if (tir.types.is_float(value.type)) {
                        llvm::APFloat number(value.type == tir.types.f32() ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble());
                        auto status = number.convertFromString(std::to_string(integer->value), llvm::APFloat::rmNearestTiesToEven);
                        if (!status) throw DiagnosticError(DiagnosticKind::Internal, llvm::toString(status.takeError()), value.span);
                        emitted = llvm::ConstantFP::get(context, number);
                    } else emitted = llvm::ConstantInt::get(type(value.type), integer->value, true);
                } else if (const auto* floating = std::get_if<TirFloat>(&value.kind)) {
                    llvm::APFloat number(value.type == tir.types.f32() ? llvm::APFloat::IEEEsingle() : llvm::APFloat::IEEEdouble());
                    auto status = number.convertFromString(floating->text, llvm::APFloat::rmNearestTiesToEven);
                    if (!status) throw DiagnosticError(DiagnosticKind::Internal, llvm::toString(status.takeError()), value.span);
                    emitted = llvm::ConstantFP::get(context, number);
                } else if (const auto* unary = std::get_if<TirNegate>(&value.kind)) {
                    auto* operand = definition(unary->operand, value.span);
                    emitted = tir.types.is_float(value.type) ? builder.CreateFNeg(operand)
                        : checked_integer(BinaryOp::Subtract, llvm::ConstantInt::get(operand->getType(), 0), operand, value.type, value.span);
                } else if (const auto* unary = std::get_if<TirBitNot>(&value.kind)) {
                    emitted = builder.CreateNot(definition(unary->operand, value.span));
                } else if (const auto* character = std::get_if<TirChar>(&value.kind)) {
                    emitted = builder.getInt32(character->value);
                } else if (const auto* string = std::get_if<TirStringLiteral>(&value.kind)) {
                    if (value.type != tir.types.string_literal() && value.type != tir.types.string()
                        && tir.types.get(value.type).kind != TypeKind::Pointer) {
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid string literal type", value.span);
                    }
                    auto* data = builder.CreateGlobalString(
                        llvm::StringRef(string->value.data(), string->value.size()), ".print.string");
                    emitted = tir.types.get(value.type).kind == TypeKind::Pointer ? static_cast<llvm::Constant*>(data) : value.type == tir.types.string()
                        ? llvm::ConstantStruct::get(managed_string_type, {data, builder.getInt64(string->value.size()), builder.getFalse()})
                        : llvm::ConstantStruct::get(string_type, {data, llvm::ConstantInt::get(size_type, string->value.size())});
                } else if (const auto* boolean = std::get_if<TirBool>(&value.kind)) {
                    emitted = builder.getInt1(boolean->value);
                } else if (std::holds_alternative<TirNone>(value.kind)) {
                    emitted = llvm::Constant::getNullValue(type(value.type));
                } else if (const auto* construct = std::get_if<TirEnumConstruct>(&value.kind)) {
                    emitted = llvm::Constant::getNullValue(type(value.type));
                    emitted = builder.CreateInsertValue(emitted, builder.getInt32(construct->variant), {0});
                    const auto offset = tir.types.variant_offset(value.type, construct->variant);
                    for (std::uint32_t i = 0; i < construct->arguments.size(); ++i)
                        emitted = builder.CreateInsertValue(emitted, definition(construct->arguments[i], value.span), {1 + offset + i});
                } else if (const auto* tag = std::get_if<TirTag>(&value.kind)) {
                    emitted = builder.CreateExtractValue(definition(tag->object, value.span), {0});
                } else if (const auto* field = std::get_if<TirEnumField>(&value.kind)) {
                    emitted = builder.CreateExtractValue(definition(field->object, value.span), {1 + field->index});
                } else if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    emitted = addressed.at(read->place.value) ? builder.CreateLoad(type(value.type), addressed[read->place.value]) : place_slots.at(read->place.value)
                        ? builder.CreateLoad(buffer_slots[*place_slots[read->place.value]].type, buffer_slots[*place_slots[read->place.value]].value)
                        : places.at(read->place.value);
                    if (!emitted) throw DiagnosticError(DiagnosticKind::Internal, "missing TIR place definition", value.span);
                } else if (const auto* construct = std::get_if<TirConstruct>(&value.kind)) {
                    emitted = llvm::PoisonValue::get(type(value.type));
                    for (std::size_t index = 0; index < construct->arguments.size(); ++index)
                        emitted = builder.CreateInsertValue(emitted,
                            definition(construct->arguments[index], value.span), {construct->fields[index]});
                } else if (const auto* field = std::get_if<TirField>(&value.kind)) {
                    emitted = builder.CreateExtractValue(definition(field->object, value.span), {field->index});
                } else if (const auto* update = std::get_if<TirUpdateField>(&value.kind)) {
                    emitted = builder.CreateInsertValue(definition(update->object, value.span),
                        definition(update->value, value.span), {update->index});
                } else if (const auto* receiver = std::get_if<TirReceiver>(&value.kind)) {
                    emitted = receiver_results.at(receiver->call.value);
                    if (!emitted)
                        throw DiagnosticError(DiagnosticKind::Internal, "missing LLVM receiver result", value.span);
                } else if (const auto* binary = std::get_if<TirBinary>(&value.kind)) {
                    auto* lhs = definition(binary->lhs, value.span);
                    auto* rhs = definition(binary->rhs, value.span);
                    const auto operand_type = function.values.at(binary->lhs.value).type;
                    const bool unsigned_integer = operand_type == tir.types.character() || (tir.types.is_integer(operand_type) && !tir.types.integer_signed(operand_type));
                    if (binary->op == BinaryOp::ShiftLeft || binary->op == BinaryOp::ShiftRight) {
                        const auto count_type = function.values.at(binary->rhs.value).type;
                        const auto runtime = module.getOrInsertFunction("__taipan_check_shift",
                            llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
                        builder.CreateCall(runtime, {integer64(rhs, count_type), builder.getInt32(tir.types.integer_width(operand_type)), builder.getInt64(value.span.start)});
                        rhs = builder.CreateZExtOrTrunc(rhs, lhs->getType());
                        emitted = binary->op == BinaryOp::ShiftLeft ? builder.CreateShl(lhs, rhs)
                            : unsigned_integer ? builder.CreateLShr(lhs, rhs) : builder.CreateAShr(lhs, rhs);
                    } else if (tir.types.is_integer(operand_type) &&
                            (binary->op == BinaryOp::Divide || binary->op == BinaryOp::FloorDivide || binary->op == BinaryOp::Modulo)) {
                        std::vector<llvm::Value*> arguments{integer64(lhs, operand_type), integer64(rhs, operand_type)};
                        std::vector<llvm::Type*> parameters{builder.getInt64Ty(), builder.getInt64Ty()};
                        const bool true_division = binary->op == BinaryOp::Divide;
                        arguments.push_back(builder.getInt32(tir.types.integer_width(operand_type)));
                        arguments.push_back(builder.getInt32(tir.types.integer_signed(operand_type)));
                        parameters.push_back(builder.getInt32Ty());
                        parameters.push_back(builder.getInt32Ty());
                        if (!true_division) {
                            arguments.push_back(builder.getInt32(binary->op == BinaryOp::Modulo ? TAIPAN_INT_MOD : TAIPAN_INT_FLOOR));
                            parameters.push_back(builder.getInt32Ty());
                        }
                        arguments.push_back(builder.getInt64(value.span.start));
                        parameters.push_back(builder.getInt64Ty());
                        const auto runtime = module.getOrInsertFunction(true_division ? "__taipan_int_ratio" : "__taipan_int_binary",
                            llvm::FunctionType::get(true_division ? builder.getDoubleTy() : builder.getInt64Ty(), parameters, false));
                        emitted = builder.CreateCall(runtime, arguments);
                        if (!true_division) emitted = builder.CreateTruncOrBitCast(emitted, type(value.type));
                    } else if (tir.types.is_float(operand_type)) {
                        switch (binary->op) {
                        case BinaryOp::Add: emitted = builder.CreateFAdd(lhs, rhs); break;
                        case BinaryOp::Subtract: emitted = builder.CreateFSub(lhs, rhs); break;
                        case BinaryOp::Multiply: emitted = builder.CreateFMul(lhs, rhs); break;
                        case BinaryOp::Divide: emitted = builder.CreateFDiv(lhs, rhs); break;
                        case BinaryOp::Less: emitted = builder.CreateFCmpOLT(lhs, rhs); break;
                        case BinaryOp::Greater: emitted = builder.CreateFCmpOGT(lhs, rhs); break;
                        case BinaryOp::Equal: emitted = builder.CreateFCmpOEQ(lhs, rhs); break;
                        case BinaryOp::NotEqual: emitted = builder.CreateFCmpUNE(lhs, rhs); break;
                        case BinaryOp::LessEqual: emitted = builder.CreateFCmpOLE(lhs, rhs); break;
                        case BinaryOp::GreaterEqual: emitted = builder.CreateFCmpOGE(lhs, rhs); break;
                        default: throw DiagnosticError(DiagnosticKind::Internal, "invalid float operation", value.span);
                        }
                    } else if (operand_type == tir.types.string()) {
                        if (cross) require_cross_runtime("__taipan_str_compare", value.span);
                        const auto runtime = module.getOrInsertFunction("__taipan_str_compare", llvm::FunctionType::get(builder.getInt32Ty(),
                            {builder.getPtrTy(), builder.getInt64Ty(), builder.getPtrTy(), builder.getInt64Ty()}, false));
                        auto* compared = builder.CreateCall(runtime, {builder.CreateExtractValue(lhs, {0}), builder.CreateExtractValue(lhs, {1}),
                            builder.CreateExtractValue(rhs, {0}), builder.CreateExtractValue(rhs, {1})});
                        if (binary->op == BinaryOp::Equal) emitted = builder.CreateICmpEQ(compared, builder.getInt32(0));
                        else if (binary->op == BinaryOp::NotEqual) emitted = builder.CreateICmpNE(compared, builder.getInt32(0));
                        else if (binary->op == BinaryOp::Less) emitted = builder.CreateICmpSLT(compared, builder.getInt32(0));
                        else if (binary->op == BinaryOp::Greater) emitted = builder.CreateICmpSGT(compared, builder.getInt32(0));
                        else if (binary->op == BinaryOp::LessEqual) emitted = builder.CreateICmpSLE(compared, builder.getInt32(0));
                        else if (binary->op == BinaryOp::GreaterEqual) emitted = builder.CreateICmpSGE(compared, builder.getInt32(0));
                        else throw DiagnosticError(DiagnosticKind::Internal, "invalid str comparison", value.span);
                    } else switch (binary->op) {
                    case BinaryOp::Add:
                    case BinaryOp::Subtract:
                    case BinaryOp::Multiply: emitted = checked_integer(binary->op, lhs, rhs, operand_type, value.span); break;
                    case BinaryOp::BitAnd: emitted = builder.CreateAnd(lhs, rhs); break;
                    case BinaryOp::BitOr: emitted = builder.CreateOr(lhs, rhs); break;
                    case BinaryOp::BitXor: emitted = builder.CreateXor(lhs, rhs); break;
                    case BinaryOp::Divide:
                        throw DiagnosticError(DiagnosticKind::Internal,
                            "unsupported division reached LLVM backend", value.span);
                    case BinaryOp::Less:
                        emitted = unsigned_integer ? builder.CreateICmpULT(lhs, rhs) : builder.CreateICmpSLT(lhs, rhs); break;
                    case BinaryOp::Greater:
                        emitted = unsigned_integer ? builder.CreateICmpUGT(lhs, rhs) : builder.CreateICmpSGT(lhs, rhs); break;
                    case BinaryOp::Equal: emitted = builder.CreateICmpEQ(lhs, rhs); break;
                    case BinaryOp::NotEqual: emitted = builder.CreateICmpNE(lhs, rhs); break;
                    case BinaryOp::LessEqual:
                        emitted = unsigned_integer ? builder.CreateICmpULE(lhs, rhs) : builder.CreateICmpSLE(lhs, rhs); break;
                    case BinaryOp::GreaterEqual:
                        emitted = unsigned_integer ? builder.CreateICmpUGE(lhs, rhs) : builder.CreateICmpSGE(lhs, rhs); break;
                    default: throw DiagnosticError(DiagnosticKind::Internal, "unknown binary operation", value.span);
                    }
                } else if (const auto* builtin = std::get_if<TirBuiltinCall>(&value.kind)) {
                    if (cross && builtin->builtin == BuiltinId::CollectionCreate)
                        require_cross_runtime("__taipan_collection_create", value.span);
                    if (cross && builtin->builtin == BuiltinId::VecCreate)
                        require_cross_runtime("__taipan_vec_create", value.span);
                    if (storage_action(builtin->builtin) == StorageAction::StoreElement
                            && boxes.moves.contains(id.value)) {
                        const auto row = builtin->arguments.back();
                        transfer_payload(id, row, definition(row, value.span));
                    }
                    if (auto* core = lower_core_builtin(builder, module, tir.types, function, *builtin, value,
                            type, definition, materialize_array, checked_integer, functions)) {
                        emitted = core;
                    } else if (builtin->builtin == BuiltinId::SyncCreate || builtin->builtin == BuiltinId::SyncReplace
                            || builtin->builtin == BuiltinId::SyncUnlock
                            || builtin->builtin == BuiltinId::SyncRead || builtin->builtin == BuiltinId::SyncWrite) {
                        if (cross) require_cross_runtime("__taipan_sync_lock", value.span);
                        auto* ptr = builder.getPtrTy();
                        auto* i32 = builder.getInt32Ty();
                        auto* i64 = builder.getInt64Ty();
                        auto* first = definition(builtin->arguments.at(0), value.span);
                        const auto data = module.getOrInsertFunction("__taipan_sync_data", llvm::FunctionType::get(ptr, {ptr}, false));
                        if (builtin->builtin == BuiltinId::SyncCreate) {
                            const auto& lock = tir.types.get(value.type);
                            const auto size = module.getDataLayout().getTypeAllocSize(type(lock.parameters.front())).getFixedValue();
                            const auto create = module.getOrInsertFunction("__taipan_sync_create",
                                llvm::FunctionType::get(ptr, {i64, i32, i64}, false));
                            emitted = builder.CreateCall(create, {builder.getInt64(size),
                                builder.getInt32(lock.kind == TypeKind::RwLock), builder.getInt64(value.span.start)});
                            builder.CreateStore(first, builder.CreateCall(data, {emitted}));
                            if (tir.types.is_storage(lock.parameters.front()))
                                transfer_to_lock(id, builtin->arguments.front(), first);
                        } else if (builtin->builtin == BuiltinId::SyncReplace) {
                            // The previous version stays in ordinary RAII
                            // slots until its last guard-local view is done.
                            const auto arg = builtin->arguments.at(1);
                            emitted = definition(arg, value.span);
                            builder.CreateStore(emitted, builder.CreateCall(data, {first}));
                            transfer_to_lock(id, arg, emitted);
                        } else if (builtin->builtin == BuiltinId::SyncUnlock) {
                            if (builtin->arguments.size() == 2) {
                                const auto arg = builtin->arguments.back();
                                auto* payload = definition(arg, value.span);
                                if (tir.types.is_storage(function.values[arg.value].type))
                                    transfer_to_lock(id, arg, payload);
                                else builder.CreateStore(payload, builder.CreateCall(data, {first}));
                            }
                            const auto unlock = module.getOrInsertFunction("__taipan_sync_unlock",
                                llvm::FunctionType::get(builder.getVoidTy(), {ptr}, false));
                            emitted = builder.CreateCall(unlock, {first});
                        } else {
                            const auto acquire = module.getOrInsertFunction("__taipan_sync_lock",
                                llvm::FunctionType::get(ptr, {ptr, i32, i64}, false));
                            const bool exclusive = managed::exclusive_lock(tir.types, value.type,
                                builtin->builtin == BuiltinId::SyncWrite);
                            auto* payload = builder.CreateCall(acquire, {first, builder.getInt32(exclusive),
                                builder.getInt64(value.span.start)});
                            emitted = builder.CreateLoad(type(value.type), payload);
                        }
                    } else if (builtin->builtin == BuiltinId::BoxCreate || builtin->builtin == BuiltinId::AllocAllocate) {
                        if (cross) require_cross_runtime("__taipan_alloc_zeroed", value.span);
                        const auto element = tir.types.get(value.type).parameters.front();
                        const auto stride = module.getDataLayout().getTypeAllocSize(type(element)).getFixedValue();
                        const bool box = builtin->builtin == BuiltinId::BoxCreate;
                        llvm::Value* count = builder.getInt64(1);
                        if (!box && !builtin->arguments.empty()) {
                            const auto n = builtin->arguments.front();
                            count = builder.CreateIntCast(definition(n, value.span), builder.getInt64Ty(),
                                tir.types.integer_signed(function.values.at(n.value).type));
                        }
                        const auto allocate = module.getOrInsertFunction("__taipan_alloc_zeroed",
                            llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt64Ty(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
                        emitted = builder.CreateCall(allocate, {count, builder.getInt64(stride), builder.getInt64(value.span.start)});
                        if (box) {
                            const auto arg = builtin->arguments.at(0);
                            auto* payload = definition(arg, value.span);
                            if (tir.types.is_resource(element)) transfer_payload(id, arg, payload);
                            builder.CreateStore(payload, emitted);
                        }
                    } else if (builtin->builtin == BuiltinId::BoxGet) {
                        const auto arg = builtin->arguments.at(0);
                        auto* owner = definition(arg, value.span);
                        emitted = builder.CreateLoad(type(value.type), owner);
                        if (boxes.moves.contains(id.value)) {
                            transfer_payload(id, arg, owner);
                            auto free = module.getOrInsertFunction("__taipan_alloc_free",
                                llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
                            builder.CreateCall(free, {owner});
                        }
                    } else if (builtin->builtin == BuiltinId::BoxSet) {
                        emitted = builder.CreateStore(definition(builtin->arguments.at(1), value.span),
                            definition(builtin->arguments.at(0), value.span));
                    } else if (builtin->builtin == BuiltinId::AllocDeallocate) {
                        if (cross) require_cross_runtime("__taipan_alloc_free", value.span);
                        const auto release = module.getOrInsertFunction("__taipan_alloc_free",
                            llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));
                        emitted = builder.CreateCall(release, {definition(builtin->arguments.at(0), value.span)});
                    } else if (builtin->builtin == BuiltinId::CharConvert) {
                        const auto argument = builtin->arguments.at(0);
                        const auto from = function.values.at(argument.value).type;
                        auto* operand = definition(argument, value.span);
                        if (from == tir.types.character()) emitted = operand;
                        else if (from == tir.types.string()) {
                            const auto runtime = module.getOrInsertFunction("__taipan_char_from_str", llvm::FunctionType::get(builder.getInt32Ty(),
                                {builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty()}, false));
                            emitted = builder.CreateCall(runtime, {builder.CreateExtractValue(operand, {0}), builder.CreateExtractValue(operand, {1}), builder.getInt64(value.span.start)});
                        } else {
                            const auto runtime = module.getOrInsertFunction("__taipan_char_from_int", llvm::FunctionType::get(builder.getInt32Ty(),
                                {builder.getInt64Ty(), builder.getInt32Ty(), builder.getInt64Ty()}, false));
                            emitted = builder.CreateCall(runtime, {integer64(operand, from), builder.getInt32(tir.types.integer_signed(from)), builder.getInt64(value.span.start)});
                        }
                    } else if (builtin->builtin == BuiltinId::StringFromChar) {
                        const auto runtime = module.getOrInsertFunction("__taipan_str_from_char", llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt32Ty()}, false));
                        auto* data = builder.CreateCall(runtime, {definition(builtin->arguments.at(0), value.span)});
                        const auto bytes = module.getOrInsertFunction("__taipan_str_bytes", llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
                        emitted = builder.CreateInsertValue(llvm::PoisonValue::get(managed_string_type), data, {0});
                        emitted = builder.CreateInsertValue(emitted, builder.CreateCall(bytes, {data}), {1});
                        emitted = builder.CreateInsertValue(emitted, builder.getTrue(), {2});
                    } else if (builtin->builtin == BuiltinId::Length && tir.types.get(function.values.at(builtin->arguments.at(0).value).type).kind == TypeKind::Slice) {
                        emitted = builder.CreateExtractValue(definition(builtin->arguments.at(0), value.span), {1});
                    } else if (builtin->builtin == BuiltinId::Length && tir.types.get(function.values.at(builtin->arguments.at(0).value).type).kind == TypeKind::Array) {
                        emitted = builder.getInt64(*tir.types.get(function.values.at(builtin->arguments.at(0).value).type).array_length);
                    } else if (is_string_builtin(builtin->builtin)) {
                        auto ids = builtin->arguments;
                        if (builtin->builtin == BuiltinId::StringRepeat && function.values.at(ids.at(0).value).type != tir.types.string()) std::swap(ids[0], ids[1]);
                        std::vector<llvm::Value*> arguments;
                        const bool split = builtin->builtin == BuiltinId::StringSplit || builtin->builtin == BuiltinId::StringRSplit;
                        // TIR evaluated keyword arguments in source order. Marshal sep and maxsplit in ABI order.
                        if (split && ids.size() == 3 && function.values.at(ids[1].value).type == tir.types.i64())
                            std::swap(ids[1], ids[2]);
                        for (const auto argument : ids) {
                            if (split && function.values.at(argument.value).type == tir.types.none()) continue;
                            auto* operand = definition(argument, value.span);
                            if (function.values.at(argument.value).type == tir.types.string()) {
                                arguments.push_back(builder.CreateExtractValue(operand, {0}));
                                arguments.push_back(builder.CreateExtractValue(operand, {1}));
                            } else arguments.push_back(operand);
                        }
                        const char* name;
                        switch (builtin->builtin) {
                        case BuiltinId::Length: name = "__taipan_str_len"; break;
                        case BuiltinId::StringConcat: name = "__taipan_str_concat"; break;
                        case BuiltinId::StringRepeat: name = "__taipan_str_repeat"; break;
                        case BuiltinId::StringIndex: name = "__taipan_str_index"; break;
                        case BuiltinId::StringSlice: name = "__taipan_str_slice"; break;
                        case BuiltinId::StringSplit:
                        case BuiltinId::StringRSplit:
                            name = "__taipan_str_split";
                            if (function.values.at(ids.back().value).type != tir.types.i64()) arguments.push_back(builder.getInt64(-1));
                            if (arguments.size() == 3) {
                                arguments.insert(arguments.begin() + 2, {llvm::ConstantPointerNull::get(builder.getPtrTy()), builder.getInt64(-1)});
                            }
                            arguments.push_back(builder.getInt32(builtin->builtin == BuiltinId::StringRSplit));
                            break;
                        case BuiltinId::StringSplitLines:
                            name = "__taipan_str_splitlines";
                            if (ids.size() == 1) arguments.push_back(builder.getInt32(0));
                            else arguments.back() = builder.CreateZExt(arguments.back(), builder.getInt32Ty());
                            break;
                        case BuiltinId::StringJoin:
                            if (tir.types.get(function.values.at(ids[1].value).type).kind == TypeKind::Slice) {
                                name = "__taipan_str_join_slice";
                                auto* view = arguments.back();
                                arguments.pop_back();
                                for (unsigned i = 0; i < 3; ++i) arguments.push_back(builder.CreateExtractValue(view, {i}));
                            } else name = "__taipan_str_join";
                            break;
                        case BuiltinId::StringRFind:
                        case BuiltinId::StringFind:
                        case BuiltinId::StringCount:
                        case BuiltinId::StringStartsWith:
                        case BuiltinId::StringEndsWith:
                            if (ids.size() == 2) arguments.push_back(builder.getInt64(0));
                            // The runtime clamps the upper bound to the scalar length.
                            if (ids.size() < 4) arguments.push_back(builder.getInt64(INT64_MAX));
                            if (builtin->builtin == BuiltinId::StringFind) name = "__taipan_str_find";
                            else if (builtin->builtin == BuiltinId::StringRFind) name = "__taipan_str_rfind";
                            else if (builtin->builtin == BuiltinId::StringCount) name = "__taipan_str_count";
                            else {
                                name = "__taipan_str_affix";
                                arguments.push_back(builder.getInt32(builtin->builtin == BuiltinId::StringEndsWith));
                            }
                            break;
                        case BuiltinId::StringReplace:
                            name = "__taipan_str_replace";
                            if (ids.size() == 3) arguments.push_back(builder.getInt64(-1));
                            break;
                        case BuiltinId::StringStrip:
                        case BuiltinId::StringLStrip:
                        case BuiltinId::StringRStrip:
                            name = builtin->builtin == BuiltinId::StringLStrip ? "__taipan_str_lstrip"
                                : builtin->builtin == BuiltinId::StringRStrip ? "__taipan_str_rstrip" : "__taipan_str_strip";
                            if (ids.size() == 1) { arguments.push_back(llvm::ConstantPointerNull::get(builder.getPtrTy())); arguments.push_back(builder.getInt64(0)); }
                            arguments.push_back(builder.getInt32(ids.size() > 1));
                            break;
                        case BuiltinId::StringUpper:
                        case BuiltinId::StringLower:
                        case BuiltinId::StringCasefold:
                            name = "__taipan_str_case";
                            arguments.push_back(builder.getInt32(builtin->builtin == BuiltinId::StringUpper ? TAIPAN_STR_UPPER
                                : builtin->builtin == BuiltinId::StringLower ? TAIPAN_STR_LOWER : TAIPAN_STR_CASEFOLD));
                            break;
                        default: {
                            const auto test = string_predicate(builtin->builtin);
                            if (!test) throw DiagnosticError(DiagnosticKind::Internal, "invalid string builtin", value.span);
                            name = "__taipan_str_test";
                            arguments.push_back(builder.getInt32(*test));
                            break;
                        }
                        }
                        std::vector<llvm::Type*> parameters;
                        for (auto* argument : arguments) parameters.push_back(argument->getType());
                        const bool string_result = value.type == tir.types.string();
                        const bool boolean_result = value.type == tir.types.boolean();
                        llvm::Type* result_type = (string_result || tir.types.is_vec(value.type)) ? static_cast<llvm::Type*>(builder.getPtrTy())
                            : boolean_result ? builder.getInt32Ty() : builder.getInt64Ty();
                        if (cross) require_cross_runtime(name, value.span);
                        const auto runtime = module.getOrInsertFunction(name, llvm::FunctionType::get(result_type, parameters, false));
                        emitted = builder.CreateCall(runtime, arguments);
                        if (boolean_result) emitted = builder.CreateICmpNE(emitted, builder.getInt32(0));
                        else if (string_result) {
                            const auto bytes = module.getOrInsertFunction("__taipan_str_bytes", llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
                            auto* length = builder.CreateCall(bytes, {emitted});
                            emitted = builder.CreateInsertValue(llvm::PoisonValue::get(managed_string_type), emitted, {0});
                            emitted = builder.CreateInsertValue(emitted, length, {1});
                            emitted = builder.CreateInsertValue(emitted, builder.getTrue(), {2});
                        }
                    } else if (builtin->builtin == BuiltinId::BufferCreate) {
                        auto* length = definition(builtin->arguments.at(0), value.span);
                        if (cross) require_cross_runtime("__taipan_buffer_alloc", value.span);
                        const auto runtime = module.getOrInsertFunction("__taipan_buffer_alloc",
                            llvm::FunctionType::get(builder.getPtrTy(), {builder.getInt64Ty()}, false));
                        auto* data = builder.CreateCall(runtime, {length});
                        if (builtin->arguments.size() == 2) {
                            // The literal is raw storage, including any NULs. Copy its
                            // exact byte count without the global's trailing terminator.
                            const auto source = builtin->arguments[1];
                            const auto& payload = function.values.at(source.value);
                            const auto* bytes = std::get_if<TirStringLiteral>(&payload.kind);
                            const auto* size = llvm::dyn_cast<llvm::ConstantInt>(length);
                            if (!bytes || payload.type != tir.types.string_literal() || !size || size->getZExtValue() != bytes->value.size())
                                throw DiagnosticError(DiagnosticKind::Internal, "invalid folded Buffer payload", value.span);
                            if (!bytes->value.empty()) {
                                auto* initial = builder.CreateExtractValue(definition(source, value.span), 0);
                                builder.CreateMemCpy(data, llvm::Align(1), initial, llvm::Align(1), length);
                            }
                        }
                        emitted = builder.CreateInsertValue(llvm::PoisonValue::get(buffer_type), data, {0});
                        emitted = builder.CreateInsertValue(emitted, length, {1});
                    } else if (builtin->builtin == BuiltinId::BufferRead || builtin->builtin == BuiltinId::BufferWrite || builtin->builtin == BuiltinId::BufferLength) {
                        auto* handle = definition(builtin->arguments.at(0), value.span);
                        auto* length = builder.CreateExtractValue(handle, {1});
                        if (builtin->builtin == BuiltinId::BufferLength) emitted = length;
                        else if (memory.buffer_bounds && memory.buffer_bounds->direct.contains(id.value)) {
                            auto* data = builder.CreateExtractValue(handle, {0});
                            auto* index = definition(builtin->arguments.at(1), value.span);
                            auto* address = builder.CreateGEP(builder.getInt8Ty(), data, index, "buffer.byte");
                            if (builtin->builtin == BuiltinId::BufferWrite) {
                                auto* byte = definition(builtin->arguments.at(2), value.span);
                                emitted = builder.CreateStore(builder.CreateTrunc(byte, builder.getInt8Ty()), address);
                            } else {
                                emitted = builder.CreateZExt(builder.CreateLoad(builder.getInt8Ty(), address), builder.getInt32Ty());
                            }
                        } else {
                            const bool write = builtin->builtin == BuiltinId::BufferWrite;
                            auto* data = builder.CreateExtractValue(handle, {0});
                            auto* index = definition(builtin->arguments.at(1), value.span);
                            std::vector<llvm::Type*> types{builder.getPtrTy(), builder.getInt64Ty(), builder.getInt64Ty()};
                            std::vector<llvm::Value*> arguments{data, length, index};
                            if (write) { types.push_back(builder.getInt32Ty()); arguments.push_back(definition(builtin->arguments.at(2), value.span)); }
                            const auto runtime = module.getOrInsertFunction(write ? "__taipan_buffer_write" : "__taipan_buffer_read",
                                llvm::FunctionType::get(write ? builder.getVoidTy() : builder.getInt32Ty(), types, false));
                            emitted = builder.CreateCall(runtime, arguments);
                        }
                    } else {
                    if (builtin->builtin == BuiltinId::Assert) {
                        if (builtin->arguments.size() != 1 || value.type != tir.types.void_type()
                                || function.values.at(builtin->arguments.front().value).type != tir.types.boolean())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid assert builtin call", value.span);
                        const auto runtime = module.getOrInsertFunction("__taipan_assert",
                            llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt32Ty(), builder.getInt64Ty()}, false));
                        emitted = builder.CreateCall(runtime, {
                            builder.CreateZExt(definition(builtin->arguments.front(), value.span), builder.getInt32Ty()),
                            builder.getInt64(value.span.start)});
                        values.at(id.value) = emitted;
                        continue;
                    }
                    if (builtin->builtin == BuiltinId::CheckRangeStep) {
                        if (builtin->arguments.size() != 1 || value.type != tir.types.void_type())
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid range step check", value.span);
                        const auto argument = builtin->arguments.front();
                        const auto argument_type = function.values.at(argument.value).type;
                        if (!tir.types.is_integer(argument_type))
                            throw DiagnosticError(DiagnosticKind::Internal, "invalid range step type", value.span);
                        auto* step = definition(argument, value.span);
                        step = integer64(step, argument_type);
                        const auto runtime = module.getOrInsertFunction("__taipan_check_range_step",
                            llvm::FunctionType::get(builder.getVoidTy(), {builder.getInt64Ty()}, false));
                        emitted = builder.CreateCall(runtime, {step});
                        values.at(id.value) = emitted;
                        continue;
                    }
                    if (builtin->builtin != BuiltinId::Print || builtin->arguments.size() != 1
                            || value.type != tir.types.void_type()) {
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid print builtin call", value.span);
                    }
                    const auto argument = builtin->arguments.front();
                    auto* printed = definition(argument, value.span);
                    std::uint32_t kind;
                    llvm::Value* scalar = builder.getInt64(0);
                    llvm::Value* data = llvm::ConstantPointerNull::get(builder.getPtrTy());
                    llvm::Value* length = llvm::ConstantInt::get(size_type, 0);
                    switch (tir.types.get(function.values.at(argument.value).type).kind) {
                    case TypeKind::NoneValue:
                        kind = TAIPAN_PRINT_STRING;
                        data = builder.CreateGlobalString("None", ".none");
                        length = llvm::ConstantInt::get(size_type, 4);
                        break;
                    case TypeKind::I8:
                    case TypeKind::I16:
                    case TypeKind::I32:
                        kind = TAIPAN_PRINT_I32;
                        scalar = builder.CreateSExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::I64:
                    case TypeKind::ISize:
                        kind = TAIPAN_PRINT_I64;
                        scalar = printed;
                        break;
                    case TypeKind::U8:
                    case TypeKind::U16:
                    case TypeKind::U32:
                        kind = TAIPAN_PRINT_U32;
                        scalar = builder.CreateZExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::U64:
                    case TypeKind::USize:
                        kind = TAIPAN_PRINT_U64;
                        scalar = printed;
                        break;
                    case TypeKind::Char:
                        kind = TAIPAN_PRINT_CHAR;
                        scalar = builder.CreateZExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::Bool:
                        kind = TAIPAN_PRINT_BOOL;
                        scalar = builder.CreateZExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::StringLiteral:
                    case TypeKind::String:
                        kind = TAIPAN_PRINT_STRING;
                        data = builder.CreateExtractValue(printed, 0);
                        length = builder.CreateExtractValue(printed, 1);
                        break;
                    case TypeKind::F32:
                    case TypeKind::F64:
                        if (cross)
                            throw DiagnosticError(DiagnosticKind::Semantic, "cross targets do not support floating-point print", value.span);
                        kind = tir.types.get(function.values.at(argument.value).type).kind == TypeKind::F32 ? TAIPAN_PRINT_F32 : TAIPAN_PRINT_F64;
                        scalar = builder.CreateBitCast(kind == TAIPAN_PRINT_F32 ? builder.CreateFPExt(printed, builder.getDoubleTy()) : printed, builder.getInt64Ty());
                        break;
                    default:
                        throw DiagnosticError(DiagnosticKind::Internal, "unsupported print argument", value.span);
                    }
                    const auto runtime = module.getOrInsertFunction("__taipan_print",
                        llvm::FunctionType::get(builder.getVoidTy(),
                            {builder.getInt32Ty(), builder.getInt64Ty(), builder.getPtrTy(), size_type}, false));
                    emitted = builder.CreateCall(runtime,
                        {builder.getInt32(kind), scalar, data, length});
                    }
                } else {
                    const auto& call = std::get<TirCall>(value.kind);
                    std::vector<llvm::Value*> arguments;
                    for (const auto argument : call.arguments) arguments.push_back(definition(argument, value.span));
                    const auto& callee = tir.functions.at(call.function.value);
                    if (callee.foreign && callee.foreign->bridge) {
                        // The bridge receives addresses of scalar cells; Clang owns the native ABI.
                        // Allocate once in the entry block, including calls inside loops.
                        llvm::IRBuilder<> allocation(&target->getEntryBlock(), target->getEntryBlock().begin());
                        auto* array_type = llvm::ArrayType::get(builder.getPtrTy(), std::max<std::size_t>(1, arguments.size()));
                        auto* cells = allocation.CreateAlloca(array_type, nullptr, "ffi.arguments");
                        std::vector<llvm::Value*> temporary_strings;
                        for (std::size_t j = 0; j < arguments.size(); ++j) {
                            const auto* conversion = std::get_if<TirBuiltinCall>(&function.values.at(call.arguments[j].value).kind);
                            if (conversion && conversion->builtin == BuiltinId::CString) temporary_strings.push_back(arguments[j]);
                            auto* cell = allocation.CreateAlloca(arguments[j]->getType(), nullptr, "ffi.argument");
                            builder.CreateStore(arguments[j], cell);
                            builder.CreateStore(cell, builder.CreateInBoundsGEP(array_type, cells, {builder.getInt32(0), builder.getInt32(j)}));
                        }
                        auto* result = value.type == tir.types.void_type() ? nullptr : allocation.CreateAlloca(type(value.type), nullptr, "ffi.result");
                        emitted = builder.CreateCall(functions.at(call.function.value), {result ? static_cast<llvm::Value*>(result) : llvm::ConstantPointerNull::get(builder.getPtrTy()), cells});
                        for (auto* temporary : temporary_strings)
                            builder.CreateCall(module.getOrInsertFunction("__taipan_buffer_free",
                                llvm::FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false)), {temporary});
                        if (result) emitted = builder.CreateLoad(type(value.type), result);
                    } else {
                        auto* invocation = builder.CreateCall(functions.at(call.function.value), arguments);
                        if (callee.foreign) invocation->setAttributes(functions.at(call.function.value)->getAttributes());
                        emitted = invocation;
                    }
                    if (tir.functions.at(call.function.value).mutates_receiver) {
                        receiver_results[id.value] = builder.CreateExtractValue(emitted, {0});
                        if (value.type != tir.types.void_type()) emitted = builder.CreateExtractValue(emitted, {1});
                    }
                }
                if (value_slots.at(id.value)) {
                    const auto slot = *value_slots[id.value];
                    store_slot(slot, emitted, release_actions(slot));
                }
                values.at(id.value) = emitted;
                // A TIR read after a loop may forward a PHI defined inside it.
                // Initialize shared snapshots at the TIR definition, not at
                // that earlier LLVM PHI, to avoid copying on every iteration.
                if (slice_roots.contains(id.value)) (void)materialize_array(id, value.span, true);
            }
            outgoing[block_id.value] = std::move(places);
            const auto& terminator = function.blocks[block_id.value].terminator;
            std::vector<ResourceLeaf> returned_data;
            if (const auto* returned = std::get_if<TirReturn>(&terminator)) {
                if (returned->value && tir.types.is_resource(function.return_type))
                    leaves(function.return_type, definition(*returned->value, {}), builder.getTrue(), returned_data);
                if (returned->receiver && tir.types.is_resource(function.parameters.front()))
                    leaves(function.parameters.front(), definition(*returned->receiver, {}), builder.getTrue(), returned_data);
            }
            cleanup_before(instructions.size(), returned_data);
            if (const auto* returned = std::get_if<TirReturn>(&terminator)) {
                // Also cover manually built TIR without source scope metadata.
                // Source cleanup points have already discarded exited scopes.
                for (std::size_t j = task_slots.size(); j > 0; --j) release_execution(task_slots[j - 1], true);
                for (std::size_t j = buffer_slots.size(); j > 0; --j)
                    discard_slot(j - 1, returned_data, release_actions(j - 1));
                for (std::size_t j = executor_slots.size(); j > 0; --j) release_execution(executor_slots[j - 1], false);
                if (returned->receiver) {
                    llvm::Value* result = llvm::PoisonValue::get(target->getReturnType());
                    result = builder.CreateInsertValue(result, definition(*returned->receiver, {}), {0});
                    if (returned->value) result = builder.CreateInsertValue(result, definition(*returned->value, {}), {1});
                    builder.CreateRet(result);
                } else if (returned->value)
                    builder.CreateRet(definition(*returned->value, {}));
                else
                    builder.CreateRetVoid();
            } else if (const auto* jump = std::get_if<TirJump>(&terminator)) {
                builder.CreateBr(blocks[jump->target.value]);
            } else {
                const auto& branch = std::get<TirBranch>(terminator);
                auto* condition = definition(branch.condition, {});
                if (condition->getType() != builder.getInt1Ty()) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid LLVM branch condition", {});
                }
                builder.CreateCondBr(condition, blocks[branch.yes.value], blocks[branch.no.value]);
            }
            if (memory.buffer_lifetime && next_release != memory.buffer_lifetime->drops.at(block_id.value).size())
                throw DiagnosticError(DiagnosticKind::Internal, "unused physical resource releases in LLVM lowering", {});
            exits[block_id.value] = builder.GetInsertBlock();
        }
        for (const auto& pending : pending_phis) {
            for (const auto predecessor : flow.predecessors[pending.block.value]) {
                auto* incoming = outgoing[predecessor.value].at(pending.place);
                if (!incoming)
                    throw DiagnosticError(DiagnosticKind::Internal, "missing TIR place definition", function.places[pending.place].span);
                pending.phi->addIncoming(incoming, exits[predecessor.value]);
            }
        }
        bool simplified;
        do {
            simplified = false;
            for (auto*& phi : phis) {
                if (!phi) continue;
                llvm::Value* replacement = nullptr;
                bool same = true;
                for (unsigned index = 0; index < phi->getNumIncomingValues(); ++index) {
                    auto* incoming = phi->getIncomingValue(index);
                    if (incoming == phi) continue;
                    if (!replacement) replacement = incoming;
                    else same &= incoming == replacement;
                }
                if (same && replacement) {
                    phi->replaceAllUsesWith(replacement);
                    phi->eraseFromParent();
                    phi = nullptr;
                    simplified = true;
                }
            }
        } while (simplified);
    }
    if (entrypoint != "main") {
        if (auto* original = module.getFunction("main")) {
            original->setName(".taipan.user.main");
            original->setLinkage(llvm::Function::InternalLinkage);
        }
    }
    llvm::Function* wrapped_entry = nullptr;
    if (auto* source_main = module.getFunction(llvm::StringRef(entrypoint.data(), entrypoint.size()));
            source_main && (source_main->getReturnType()->isVoidTy() || entrypoint.starts_with(".contract."))) {
        const bool property = !source_main->arg_empty();
        if (property && entrypoint == "main")
            throw DiagnosticError(DiagnosticKind::Internal, "None main with parameters reached LLVM backend", {});
        if (property && cross)
            throw DiagnosticError(DiagnosticKind::Semantic, "property tests require a hosted native target", {});
        wrapped_entry = source_main;
        source_main->setName(".taipan.main");
        source_main->setLinkage(llvm::Function::InternalLinkage);
        auto* signature = property
            ? llvm::FunctionType::get(builder.getInt32Ty(), {builder.getInt32Ty(), builder.getPtrTy()}, false)
            : llvm::FunctionType::get(builder.getInt32Ty(), false);
        auto* entry = llvm::Function::Create(signature, llvm::Function::ExternalLinkage, "main", module);
        builder.SetInsertPoint(llvm::BasicBlock::Create(context, "entry", entry));
        std::vector<llvm::Value*> args, vectors;
        if (property) {
            // Only a validated @property can be selected as a parameterized test.
            const auto index = std::find(functions.begin(), functions.end(), source_main) - functions.begin();
            const auto& parameters = tir.functions.at(index).parameters;
            auto* run = llvm::BasicBlock::Create(context, "property", entry);
            auto* invalid = llvm::BasicBlock::Create(context, "invalid", entry);
            builder.CreateCondBr(builder.CreateICmpEQ(entry->getArg(0), builder.getInt32(parameters.size() + 1)), run, invalid);
            builder.SetInsertPoint(invalid);
            builder.CreateRet(builder.getInt32(2));
            builder.SetInsertPoint(run);
            for (auto parameter : parameters) {
                const bool vector = tir.types.is_vec(parameter);
                const auto element = vector ? tir.types.get(parameter).parameters.front() : parameter;
                const auto width = element == tir.types.boolean() ? 1 : tir.types.integer_width(element);
                auto* slot = builder.CreateGEP(builder.getPtrTy(), entry->getArg(1), builder.getInt32(args.size() + 1));
                auto* text = builder.CreateLoad(builder.getPtrTy(), slot);
                auto decode = module.getOrInsertFunction(vector ? "__taipan_property_vector" : "__taipan_property_scalar",
                    llvm::FunctionType::get(vector ? static_cast<llvm::Type*>(builder.getPtrTy()) : builder.getInt64Ty(),
                                            {builder.getPtrTy(), builder.getInt32Ty()}, false));
                auto* value = builder.CreateCall(decode, {text, builder.getInt32(width)});
                if (vector) {
                    vectors.push_back(value);
                    args.push_back(value);
                } else args.push_back(builder.CreateTruncOrBitCast(value, type(element)));
            }
        }
        auto* accepted = builder.CreateCall(source_main, args);
        for (auto* vector : vectors) {
            auto drop = module.getOrInsertFunction("__taipan_vec_free", builder.getVoidTy(), builder.getPtrTy());
            builder.CreateCall(drop, {vector});
        }
        // Exit 77 indicates an input outside the contract, never a pass.
        if (entrypoint.starts_with(".contract."))
            builder.CreateRet(builder.CreateSelect(accepted, builder.getInt32(0), builder.getInt32(77)));
        else builder.CreateRet(builder.getInt32(0));
    }
    for (const auto& path : bridges) {
        auto buffer = llvm::MemoryBuffer::getFile(path);
        if (!buffer) throw std::runtime_error("cannot read foreign bridge: " + buffer.getError().message());
        auto imported = llvm::parseBitcodeFile((*buffer)->getMemBufferRef(), context);
        if (!imported) throw std::runtime_error("cannot read Clang bridge bitcode: " + llvm::toString(imported.takeError()));
        if ((*imported)->getDataLayout() != module.getDataLayout()
            || (*imported)->getTargetTriple().getArch() != triple.getArch())
            throw std::runtime_error("Clang bridge target does not match taipanc");
        if (llvm::Linker::linkModules(module, std::move(*imported), llvm::Linker::Flags::LinkOnlyNeeded))
            throw std::runtime_error("cannot link foreign bridge bitcode");
    }
    if (cross) validate_cross_runtime(module);
    // Preserve the floating-point ABI and ISA when LLD creates the ThinLTO
    // target machine from bitcode, independently of the compiler instance.
    if (rv64) for (auto& function : module)
        if (!function.isDeclaration()) function.addFnAttr("target-features", features);
    std::string errors;
    llvm::raw_string_ostream error_stream(errors);
    if (llvm::verifyModule(module, &error_stream)) {
        throw DiagnosticError(DiagnosticKind::Internal, "invalid LLVM module: " + errors, {});
    }
    if (object && options.thin_lto) {
        // Optimize the complete module before partitioning: pre-link DCE must
        // see cross-partition uses of C++ linkonce_odr statics and COMDATs.
        auto process = [&](llvm::Module& unit, bool prelink) {
            llvm::LoopAnalysisManager loops;
            llvm::FunctionAnalysisManager functions;
            llvm::CGSCCAnalysisManager calls;
            llvm::ModuleAnalysisManager modules;
            llvm::PassBuilder passes(machine.get());
            passes.registerModuleAnalyses(modules);
            passes.registerCGSCCAnalyses(calls);
            passes.registerFunctionAnalyses(functions);
            passes.registerLoopAnalyses(loops);
            passes.crossRegisterProxies(loops, functions, calls, modules);
            if (prelink) {
                auto pipeline = passes.buildThinLTOPreLinkDefaultPipeline(llvm::OptimizationLevel::O2);
                pipeline.run(unit, modules);
            }
            std::string errors;
            llvm::raw_string_ostream error_stream(errors);
            if (llvm::verifyModule(unit, &error_stream))
                throw DiagnosticError(DiagnosticKind::Internal, "invalid ThinLTO partition: " + errors, {});
            if (prelink) return std::string{};
            const auto& index = modules.getResult<llvm::ModuleSummaryIndexAnalysis>(unit);
            std::string bytes;
            llvm::raw_string_ostream stream(bytes);
            llvm::WriteBitcodeToFile(unit, stream, false, &index, true);
            return bytes;
        };
        (void)process(module, true);
        std::size_t instructions = 0, largest = 0;
        bool assembly = !module.getModuleInlineAsm().empty();
        unsigned independent = 0;
        for (const auto& function : module) if (!function.isDeclaration()) {
            instructions += function.getInstructionCount();
            largest = std::max<std::size_t>(largest, function.getInstructionCount());
            for (const auto& block : function) for (const auto& instruction : block)
                if (const auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction); call && call->isInlineAsm()) assembly = true;
            independent += function.getInstructionCount() >= 64;
        }
        // A single-output object remains one ThinLTO bitcode file. Executable
        // builds can hand multiple independently optimized partitions to LLD.
        unsigned units = !partitions || assembly ? 1 : std::max(1U, std::min({
            std::max(1U, options.max_threads), independent,
            static_cast<unsigned>(std::min<std::size_t>(instructions / 8192, 256)),
            static_cast<unsigned>(std::min<std::size_t>(1 + (instructions - largest) / 8192, 256))}));
        auto write = [&](llvm::Module& unit) { return process(unit, false); };
        if (units == 1) {
            auto bytes = write(module);
            if (partitions) { partitions->push_back(std::move(bytes)); return {}; }
            return bytes;
        }
        // SplitModule externalizes locals. Give them a content-derived private
        // namespace before splitting so separate Taipan/C bitcode inputs cannot
        // accidentally share internal state or a string/array symbol.
        std::string original;
        llvm::raw_string_ostream original_stream(original);
        llvm::WriteBitcodeToFile(module, original_stream);
        llvm::MD5 hash;
        hash.update(original);
        llvm::MD5::MD5Result digest;
        hash.final(digest);
        llvm::SmallString<32> identity;
        llvm::MD5::stringifyResult(digest, identity);
        const auto prefix = ".taipan.lto." + identity.str().str() + ".";
        unsigned local = 0;
        for (auto& value : module.global_values()) if (value.hasLocalLinkage()) {
            value.setName(prefix + std::to_string(local++));
        }
        llvm::SplitModule(module, units, [&](std::unique_ptr<llvm::Module> unit) {
            unit->setModuleIdentifier(prefix + std::to_string(partitions->size()));
            for (auto& value : unit->global_values()) if (value.getName().starts_with(prefix) && !value.hasLocalLinkage())
                value.setVisibility(llvm::GlobalValue::HiddenVisibility);
            partitions->push_back(write(*unit));
        });
        if (options.used_units) *options.used_units = units;
        return {};
    }
    if (object) {
        if (partitions && options.incremental && bridges.empty()
                && emit_incremental(module, *machine, functions, wrapped_entry, *options.incremental, *partitions)) {
            if (options.used_units) *options.used_units = partitions->size();
            return {};
        }
        return emit_native_object(module, *machine);
    }
    std::string output;
    llvm::raw_string_ostream stream(output);
    module.print(stream, nullptr);
    return output;
}

}
