#include "driver/driver.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/frontend.hpp"
#include "analysis/memory.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void reject(const std::string& source, const char* message) {
    try { (void)taipan::compile(source, taipan::OutputKind::Check); }
    catch (const taipan::DiagnosticError& error) {
        if (std::string(error.what()).find(message) == std::string::npos) throw std::runtime_error(error.what());
        return;
    }
    throw std::runtime_error("invalid pointer lifetime accepted");
}
}
int main() {
    using namespace taipan;
    try {
        reject("def f() -> i32*:\n    x: i32 = 1\n    unsafe:\n        return &x\n", "function-local storage");
        reject("def f() -> i32*:\n    x: i32 = 1\n    unsafe:\n        p: auto = &x\n        q: auto = p\n        return q\n", "function-local storage");
        reject("def identity[T](x: T) -> T:\n    return x\ndef f() -> i32*:\n    x: i32 = 1\n    unsafe:\n        return identity(&x)\n", "function-local storage");
        reject("def f(out: i32**) -> None:\n    x: i32 = 1\n    unsafe:\n        *out = &x\n", "escapes through an indirect store");
        reject("def set(out: i32**, p: i32*) -> None:\n    unsafe:\n        *out = p\ndef f(out: i32**) -> None:\n    x: i32 = 1\n    unsafe:\n        set(out, &x)\n", "pointer call");
        (void)compile("def load(p: i32**) -> i32*:\n    unsafe:\n        return *p\ndef f(p: i32*) -> i32*:\n    unsafe:\n        q: auto = &p\n        return load(q)\n", OutputKind::Check);
        const auto frontend = analyze_source("def f() -> i32:\n    x: i32 = 1\n    unsafe:\n        p: auto = &x\n        *p = 2\n    return x\n");
        const auto tir = lower_tir(frontend.ast, frontend.semantics);
        const auto facts = analyze_memory(tir);
        const auto plan = plan_memory(tir, facts);
        if (plan.functions[0].places[0] != Placement::Stack || plan.functions[0].places[1] != Placement::Register
            || facts.functions[0].places[0].mutability != BindingMutability::Mutable)
            throw std::runtime_error("address placement or pointee mutation was not planned");
        const auto plain = compile("def f(x: i32) -> i32:\n    return x\n", OutputKind::Llvm);
        if (plain.find("alloca") != std::string::npos) throw std::runtime_error("plain values acquired address storage");
        const auto pointer = compile("def f() -> i32:\n    x: i32 = 1\n    unsafe:\n        p: auto = &x\n        *p = 42\n    return x\n", OutputKind::Llvm);
        if (pointer.find("addressed.value") == std::string::npos || pointer.find("store i32 42") == std::string::npos) throw std::runtime_error("missing pointer memory operations");
        std::cout << "generic/pointer core checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
