#pragma once

#include "taipan/semantic/hosted.hpp"
#include "taipan/support/diagnostic.hpp"
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <set>

namespace taipan {

// A source function with a libc name (notably rename or stat) must not
// interpose a call from one of the hosted archive members.
inline void reserve_hosted_symbols(const HostedFunction& fn, std::set<std::string_view>& names) {
    const auto group = fn.module();
    if (group == "std.io" || group == "std.fs")
        names.insert({"feof", "ferror", "fread", "fwrite", "realloc", "memchr", "__errno_location"});
    if (group == "std.io")
        names.insert({"clearerr", "fflush", "flockfile", "fputc", "funlockfile", "getline", "stdin", "stdout", "stderr"});
    if (group == "std.fs")
        names.insert({"fclose", "fopen", "getcwd", "mkdir", "rename", "rmdir", "stat", "unlink"});
    if (group == "std.random") names.insert({"getentropy", "getpid", "clock_gettime"});
    if (group == "std.time")
        names.insert({"clock_gettime", "clock_nanosleep", "sched_yield", "fprintf", "stderr"});
    names.insert({"malloc", "free", "memcpy", "memcmp", "memset", "strlen", "write", "_Exit"});
}

template<class Argument>
llvm::Value* lower_hosted(llvm::IRBuilder<>& builder, llvm::Module& module, const HostedFunction& fn,
        llvm::Type* result_type, llvm::Type* string_type, Argument argument, Span span) {
    std::vector<llvm::Value*> args;
    for (unsigned i = 0; i < fn.arity; ++i) {
        auto* input = argument(i);
        if (fn.input == HostedInput::Text) {
            args.push_back(builder.CreateExtractValue(input, 0));
            args.push_back(builder.CreateExtractValue(input, 1));
        } else args.push_back(input);
    }
    if (fn.call == HostedCall::Offset) args.push_back(builder.getInt64(span.start));

    auto* output_type = fn.result == HostedResult::ResultText ? static_cast<llvm::Type*>(builder.getPtrTy())
                      : fn.result == HostedResult::ResultBuffer ? result_type->getStructElementType(1)
                      : fn.result == HostedResult::ResultSize ? builder.getInt64Ty() : nullptr;
    llvm::AllocaInst* output = nullptr;
    if (output_type) {
        // One slot per call site, even when the call executes inside a loop.
        auto& entry = builder.GetInsertBlock()->getParent()->getEntryBlock();
        llvm::IRBuilder<> storage(&entry, entry.getFirstInsertionPt());
        output = storage.CreateAlloca(output_type, nullptr, "io.output");
        args.push_back(output);
    }
    llvm::Type* native = result_type;
    if (fn.checked_result() || fn.result == HostedResult::Bool) native = builder.getInt32Ty();
    if (fn.result == HostedResult::Text) native = builder.getPtrTy();
    std::vector<llvm::Type*> parameters;
    for (auto* arg : args) parameters.push_back(arg->getType());
    // The original millisecond timer keeps its runtime ABI.
    const auto name = fn.builtin == BuiltinId::TimeSleepMs ? "__taipan_sleep_ms"
        : "__taipan_" + std::string(fn.module().substr(4)) + "_" + std::string(fn.name());
    const auto callee = module.getOrInsertFunction(name, llvm::FunctionType::get(native, parameters, false));
    auto* call = builder.CreateCall(callee, args);

    auto owned_text = [&](llvm::Value* data) {
        const auto bytes = module.getOrInsertFunction("__taipan_str_bytes",
            llvm::FunctionType::get(builder.getInt64Ty(), {builder.getPtrTy()}, false));
        auto* text = builder.CreateInsertValue(llvm::PoisonValue::get(string_type), data, {0});
        text = builder.CreateInsertValue(text, builder.CreateCall(bytes, {data}), {1});
        return builder.CreateInsertValue(text, builder.getTrue(), {2});
    };
    if (fn.result == HostedResult::Text) return owned_text(call);
    if (fn.result == HostedResult::Bool) return builder.CreateICmpNE(call, builder.getInt32(0));
    if (!fn.checked_result()) return call;

    // Use the ordinary Result layout and RAII guards. A failed text read has
    // no allocation and must never call __taipan_str_bytes on the null slot.
    auto* failed = builder.CreateICmpNE(call, builder.getInt32(0));
    auto* result = builder.CreateInsertValue(llvm::Constant::getNullValue(result_type),
                                              builder.CreateZExt(failed, builder.getInt32Ty()), {0});
    result = builder.CreateInsertValue(result, call, {2});
    if (!output) return result;
    auto* before = builder.GetInsertBlock();
    auto* success = llvm::BasicBlock::Create(module.getContext(), "io.ok", before->getParent());
    auto* done = llvm::BasicBlock::Create(module.getContext(), "io.done", before->getParent());
    builder.CreateCondBr(failed, done, success);
    builder.SetInsertPoint(success);
    llvm::Value* payload = builder.CreateLoad(output_type, output);
    if (fn.result == HostedResult::ResultText) payload = owned_text(payload);
    auto* ok = builder.CreateInsertValue(result, payload, {1});
    builder.CreateBr(done);
    builder.SetInsertPoint(done);
    auto* merged = builder.CreatePHI(result_type, 2, "io.result");
    merged->addIncoming(result, before);
    merged->addIncoming(ok, success);
    return merged;
}

} // namespace taipan
