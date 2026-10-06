#include "backend/llvm/llvm.hpp"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Target/TargetMachine.h>
#include <memory>
#include <mutex>
#include <llvm/Support/raw_ostream.h>
#include "taipan/runtime.h"
#include "taipan/support/diagnostic.hpp"

namespace taipan {

std::string emit_llvm(const Tir& tir, const MemoryPlan& plan, bool object) {
    if (plan.functions.size() != tir.functions.size()) {
        throw DiagnosticError(DiagnosticKind::Internal, "invalid memory plan in LLVM lowering", {});
    }
    llvm::LLVMContext context;
    llvm::Module module("taipan", context);
    static std::once_flag initialization;
    std::call_once(initialization, [] {
        if (llvm::InitializeNativeTarget() || llvm::InitializeNativeTargetAsmPrinter()) {
            throw DiagnosticError(DiagnosticKind::Internal, "cannot initialize native LLVM target", {});
        }
    });
    const llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
    std::string target_error;
    const auto* target_description = llvm::TargetRegistry::lookupTarget(triple, target_error);
    if (!target_description) throw DiagnosticError(DiagnosticKind::Internal, target_error, {});
    std::unique_ptr<llvm::TargetMachine> machine(target_description->createTargetMachine(
        triple, "generic", "", llvm::TargetOptions{}, llvm::Reloc::PIC_));
    if (!machine) throw DiagnosticError(DiagnosticKind::Internal, "cannot create target machine", {});
    module.setTargetTriple(triple);
    module.setDataLayout(machine->createDataLayout());
    llvm::IRBuilder<> builder(context);
    auto* size_type = builder.getIntPtrTy(module.getDataLayout());
    auto* string_type = llvm::StructType::get(builder.getPtrTy(), size_type);
    auto type = [&](TypeId id) -> llvm::Type* {
        switch (tir.types.get(id).kind) {
        case TypeKind::I32:
        case TypeKind::U32: return builder.getInt32Ty();
        case TypeKind::I64: return builder.getInt64Ty();
        case TypeKind::Bool: return builder.getInt1Ty();
        case TypeKind::Void: return builder.getVoidTy();
        case TypeKind::StringLiteral: return string_type;
        default: throw DiagnosticError(DiagnosticKind::Internal, "non-concrete type reached backend", {});
        }
    };
    std::vector<llvm::Function*> functions;
    for (const auto& function : tir.functions) {
        std::vector<llvm::Type*> parameters;
        for (const auto parameter : function.parameters) parameters.push_back(type(parameter));
        functions.push_back(llvm::Function::Create(
            llvm::FunctionType::get(type(function.return_type), parameters, false),
            llvm::Function::ExternalLinkage, function.name, module));
        if (function.inline_hint) functions.back()->addFnAttr(llvm::Attribute::InlineHint);
    }
    for (std::size_t i = 0; i < tir.functions.size(); ++i) {
        const auto& function = tir.functions[i];
        const auto& memory = plan.functions[i];
        const auto flow = analyze_control_flow(function);
        if (memory.places.size() != function.places.size()) {
            throw DiagnosticError(DiagnosticKind::Internal, "invalid memory plan in LLVM lowering", {});
        }
        auto* target = functions.at(function.id.value);
        std::vector<llvm::BasicBlock*> blocks(function.blocks.size());
        blocks[function.entry.value] = llvm::BasicBlock::Create(context, "entry", target);
        for (const auto& block : function.blocks) {
            if (block.id != function.entry)
                blocks[block.id.value] = llvm::BasicBlock::Create(context,
                    "block" + std::to_string(block.id.value), target);
        }
        std::vector<llvm::Value*> values(function.values.size());
        std::vector<llvm::Value*> parameters(function.places.size());
        for (std::size_t j = 0; j < function.places.size(); ++j) {
            const auto& place = function.places[j];
            if (memory.places[j] != Placement::Register) {
                throw DiagnosticError(DiagnosticKind::Internal, "unsupported scalar placement", place.span);
            }
            if (place.parameter) {
                if (*place.parameter >= target->arg_size()) {
                    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR parameter", place.span);
                }
                parameters[j] = target->getArg(*place.parameter);
            }
        }
        auto definition = [&](ValueId id, Span span) {
            auto* value = values.at(id.value);
            if (!value) throw DiagnosticError(DiagnosticKind::Internal, "missing TIR value definition", span);
            return value;
        };
        std::vector<std::vector<llvm::Value*>> outgoing(function.blocks.size());
        for (const auto block_id : flow.order) {
            builder.SetInsertPoint(blocks[block_id.value]);
            auto places = parameters;
            if (block_id != function.entry) {
                const auto& predecessors = flow.predecessors[block_id.value];
                places = outgoing[predecessors.front().value];
                for (std::size_t j = 0; j < places.size(); ++j) {
                    bool initialized = places[j] != nullptr;
                    bool same = true;
                    for (const auto predecessor : predecessors) {
                        auto* incoming = outgoing[predecessor.value][j];
                        initialized &= incoming != nullptr;
                        same &= incoming == places[j];
                    }
                    if (!initialized) {
                        places[j] = nullptr;
                    } else if (!same) {
                        auto* phi = builder.CreatePHI(type(function.places[j].type), predecessors.size());
                        for (const auto predecessor : predecessors)
                            phi->addIncoming(outgoing[predecessor.value][j], blocks[predecessor.value]);
                        places[j] = phi;
                    }
                }
            }
            for (const auto& instruction : function.blocks[block_id.value].instructions) {
                if (const auto* assign = std::get_if<TirAssign>(&instruction)) {
                    places.at(assign->place.value) = definition(assign->value, function.places.at(assign->place.value).span);
                    continue;
                }
                const auto id = std::get<ValueId>(instruction);
                const auto& value = function.values.at(id.value);
                llvm::Value* emitted;
                if (const auto* integer = std::get_if<TirInteger>(&value.kind)) {
                    emitted = llvm::ConstantInt::get(type(value.type), integer->value, true);
                } else if (const auto* string = std::get_if<TirStringLiteral>(&value.kind)) {
                    if (value.type != tir.types.string_literal()) {
                        throw DiagnosticError(DiagnosticKind::Internal, "invalid string literal type", value.span);
                    }
                    auto* data = builder.CreateGlobalString(
                        llvm::StringRef(string->value.data(), string->value.size()), ".print.string");
                    emitted = llvm::ConstantStruct::get(string_type,
                        {data, llvm::ConstantInt::get(size_type, string->value.size())});
                } else if (const auto* boolean = std::get_if<TirBool>(&value.kind)) {
                    emitted = builder.getInt1(boolean->value);
                } else if (const auto* read = std::get_if<TirRead>(&value.kind)) {
                    emitted = places.at(read->place.value);
                    if (!emitted) throw DiagnosticError(DiagnosticKind::Internal, "missing TIR place definition", value.span);
                } else if (const auto* binary = std::get_if<TirBinary>(&value.kind)) {
                    auto* lhs = definition(binary->lhs, value.span);
                    auto* rhs = definition(binary->rhs, value.span);
                    const auto operand_type = function.values.at(binary->lhs.value).type;
                    const bool unsigned_integer = operand_type == tir.types.u32();
                    switch (binary->op) {
                    case BinaryOp::Add: emitted = builder.CreateAdd(lhs, rhs); break;
                    case BinaryOp::Subtract: emitted = builder.CreateSub(lhs, rhs); break;
                    case BinaryOp::Multiply: emitted = builder.CreateMul(lhs, rhs); break;
                    case BinaryOp::Divide:
                        throw DiagnosticError(DiagnosticKind::Internal,
                            "unsupported division reached LLVM backend", value.span);
                    case BinaryOp::Less:
                        emitted = unsigned_integer ? builder.CreateICmpULT(lhs, rhs) : builder.CreateICmpSLT(lhs, rhs); break;
                    case BinaryOp::Greater:
                        emitted = unsigned_integer ? builder.CreateICmpUGT(lhs, rhs) : builder.CreateICmpSGT(lhs, rhs); break;
                    case BinaryOp::Equal: emitted = builder.CreateICmpEQ(lhs, rhs); break;
                    default: throw DiagnosticError(DiagnosticKind::Internal, "unknown binary operation", value.span);
                    }
                } else if (const auto* builtin = std::get_if<TirBuiltinCall>(&value.kind)) {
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
                    case TypeKind::I32:
                        kind = TAIPAN_PRINT_I32;
                        scalar = builder.CreateSExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::I64:
                        kind = TAIPAN_PRINT_I64;
                        scalar = printed;
                        break;
                    case TypeKind::U32:
                        kind = TAIPAN_PRINT_U32;
                        scalar = builder.CreateZExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::Bool:
                        kind = TAIPAN_PRINT_BOOL;
                        scalar = builder.CreateZExt(printed, builder.getInt64Ty());
                        break;
                    case TypeKind::StringLiteral:
                        kind = TAIPAN_PRINT_STRING;
                        data = builder.CreateExtractValue(printed, 0);
                        length = builder.CreateExtractValue(printed, 1);
                        break;
                    default:
                        throw DiagnosticError(DiagnosticKind::Internal, "unsupported print argument", value.span);
                    }
                    const auto runtime = module.getOrInsertFunction("__taipan_print",
                        llvm::FunctionType::get(builder.getVoidTy(),
                            {builder.getInt32Ty(), builder.getInt64Ty(), builder.getPtrTy(), size_type}, false));
                    emitted = builder.CreateCall(runtime,
                        {builder.getInt32(kind), scalar, data, length});
                } else {
                    const auto& call = std::get<TirCall>(value.kind);
                    std::vector<llvm::Value*> arguments;
                    for (const auto argument : call.arguments) arguments.push_back(definition(argument, value.span));
                    emitted = builder.CreateCall(functions.at(call.function.value), arguments);
                }
                values.at(id.value) = emitted;
            }
            outgoing[block_id.value] = std::move(places);
            const auto& terminator = function.blocks[block_id.value].terminator;
            if (const auto* returned = std::get_if<TirReturn>(&terminator)) {
                if (returned->value)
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
        }
    }
    std::string errors;
    llvm::raw_string_ostream error_stream(errors);
    if (llvm::verifyModule(module, &error_stream)) {
        throw DiagnosticError(DiagnosticKind::Internal, "invalid LLVM module: " + errors, {});
    }
    if (object) {
        llvm::SmallVector<char, 0> bytes;
        llvm::raw_svector_ostream stream(bytes);
        llvm::legacy::PassManager passes;
        if (machine->addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile)) {
            throw DiagnosticError(DiagnosticKind::Internal, "target cannot emit object files", {});
        }
        passes.run(module);
        return std::string(bytes.begin(), bytes.end());
    }
    std::string output;
    llvm::raw_string_ostream stream(output);
    module.print(stream, nullptr);
    return output;
}

}
