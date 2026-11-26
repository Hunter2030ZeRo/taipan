#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include "analysis/memory.hpp"
#include "backend/llvm/llvm.hpp"

namespace {
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        if (std::string(error.what()).find(message) != std::string::npos) return;
        throw;
    }
    throw std::runtime_error("invalid source accepted: " + source);
}
}

int main() {
    try {
        using namespace taipan;
        for (const auto& source : {
            "def f() -> None:\n    for i in range(3):\n        continue\n",
            "def f() -> i32:\n    for i in range(3):\n        return 1\n    else:\n        return 2\n",
            "def f() -> i32:\n    while True:\n        return 1\n    else:\n        return 2\n",
            "@no_alloc\ndef f(step: i64) -> None:\n    for i in range(0, 2, step):\n        break\n",
            "def f() -> None:\n    while True:\n        for i in range(0):\n            break\n        else:\n            break\n",
            "def f() -> None:\n    for i in range(2):\n        for j in range(0):\n            continue\n        else:\n            continue\n"}) {
            const auto frontend = analyze_source(source);
            const auto tir = lower_tir(frontend.ast, frontend.semantics);
            const auto analysis = analyze_memory(tir);
            const auto llvm = emit_llvm(tir, plan_memory(tir, analysis));
            if (llvm.find("alloca") != std::string::npos || llvm.find("store ") != std::string::npos)
                throw std::runtime_error("range required stack storage");
        }
        const auto frontend = analyze_source("def f(n: u32) -> None:\n    for i in range(n):\n        print(i)\n");
        const auto& loop = std::get<AstForStmt>(frontend.ast.stmt(frontend.ast.functions()[0].body[0]).kind);
        if (frontend.semantics.ranges.at(loop.iterable).element_type != frontend.semantics.types.u32())
            throw std::runtime_error("range lost argument type");
        reject("def f() -> None:\n    break\n", "enclosing loop");
        reject("def f() -> None:\n    continue\n", "enclosing loop");
        reject("def f() -> None:\n    for i in range(2):\n        break\n        print(i)\n", "unreachable");
        reject("def f() -> None:\n    for i in range(0):\n        continue\n    else:\n        break\n", "enclosing loop");
        reject("def f() -> i32:\n    for i in range(2):\n        break\n    else:\n        return 1\n", "every path");
        reject("def f() -> None:\n    for i in range(0, 2, 0):\n        break\n", "step must not be zero");
        reject("def f() -> None:\n    for i in range(0, 2, 3 - 3):\n        break\n", "step must not be zero");
        reject("def f() -> None:\n    step: i32 = 2 - 2\n    for i in range(0, 2, step):\n        break\n", "step must not be zero");
        reject("def f() -> None:\n    step: i32 = 65536 * 65536\n    for i in range(0, 2, step):\n        break\n", "overflow");
        reject("def f() -> None:\n    for i in range():\n        break\n", "one to three");
        reject("def f() -> None:\n    for i in range(1, 2, 3, 4):\n        break\n", "one to three");
        reject("def f() -> None:\n    for i in range(True):\n        break\n", "integer arguments");
        reject("def f(a: i32, b: i64) -> None:\n    for i in range(a, b):\n        break\n", "expected i32");
        reject("def f() -> None:\n    for i in range(1):\n        break\n    print(i)\n", "unknown local");
        reject("def f() -> None:\n    print(range(1))\n", "only as a for iterable");
        reject("def f() -> None:\n    for i in 3:\n        break\n", "builtin range");
        reject("def range(n: i64) -> i64:\n    return n\ndef f() -> None:\n    for i in range(1):\n        break\n", "builtin range");
        reject("def __taipan_check_range_step() -> None:\n    return\ndef f(step: i64) -> None:\n    for i in range(0, 1, step):\n        break\n", "runtime symbol conflicts");
        reject("def __taipan_check_range_step() -> None:\n    return\ndef f() -> None:\n    print(1)\n", "runtime symbol conflicts");
        reject("def __taipan_print() -> None:\n    return\ndef f(step: i64) -> None:\n    for i in range(0, 1, step):\n        break\n", "runtime symbol conflicts");
        std::cout << "range semantics, loop transfers and register lowering passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
