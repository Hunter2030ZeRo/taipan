#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid diagnostic span");
        return;
    }
    throw std::runtime_error("invalid generic or pointer program accepted");
}
}
int main() {
    using namespace taipan;
    try {
        const std::string identity = "def identity[T](value: T) -> T:\n    return value\n";
        const auto source = identity +
            "struct Pair[T]:\n    first: T\n    second: T\n    def get(self) -> T:\n        return self.first\n"
            "def f() -> None:\n    a: i32 = identity(1)\n    b: auto = identity[i32](a)\n"
            "    pair: Pair[i64] = Pair(1, 2)\n    print(pair.get())\n    print(identity(\"a\"))\n"
            "    unsafe:\n        pointer: i32* = &a\n        nested: i32** = &pointer\n        *pointer = 3\n        print(**nested)\n";
        const auto result = analyze_source(source);
        require(result.ast.generic_source() && !result.ast.generic_source()->functions()[0].generics.empty(), "original generic source was lost");
        unsigned instances = 0;
        for (const auto& function : result.ast.functions()) if (function.name == "identity[i32]") ++instances;
        require(instances == 1, "generic instance was not reused");
        require(!result.semantics.addresses.empty(), "address annotation missing");
        const auto formatted = format_source(source);
        require(format_source(formatted) == formatted, "generic/pointer formatter is not idempotent");
        require(formatted.find("nested: i32** = &pointer") != std::string::npos, "pointer type formatting is not canonical");
        (void)analyze_source(formatted);
        (void)analyze_source(identity + "def f() -> None:\n    x: auto = identity(None)\n    y: Optional[i64] = identity(None)\n    z: auto = identity[Optional[i64]](1)\n    print(x)\n");
        const auto effects = analyze_source(
            "def change_local(p: i64*) -> None:\n    value: i64 = 0\n    unsafe:\n        slot: auto = &p\n        *slot = &value\n"
            "struct S:\n    x: i64\n    def read(self) -> i64:\n        unsafe:\n            p: auto = &self.x\n            return *p\n"
            "    def touch(self) -> None:\n        unsafe:\n            p: auto = &self.x\n            change_local(p)\n");
        for (const auto& info : effects.semantics.functions) {
            require(!info.mutates_receiver, "read/rebinding a local pointer falsely mutates the receiver");
            if (effects.ast.function(info.id).name == "change_local") require(info.parameters.front().access != AccessMode::InOut, "local pointer rebinding was classified as a pointee write");
        }
        (void)analyze_source("proto P[R]:\n    def combine(self, other: R) -> Self\n"
            "@follows(P[A])\nstruct A:\n    x: i64\n    def combine(self, other: A) -> Self:\n        return A(self.x + other.x)\n"
            "def combine[T: P[T]](a: T, b: T) -> T:\n    return a.combine(b)\n"
            "def f() -> None:\n    print(combine(A(1), A(2)).x)\n");
        reject(identity + "def f() -> None:\n    x: auto = identity[i64, i32](1)\n", "type argument count");
        reject("struct Pair[T]:\n    a: T\n    b: T\ndef f(a: i32, b: i64) -> None:\n    x: auto = Pair(a, b)\n", "conflicting inference");
        reject("def f[T, T](x: T) -> T:\n    return x\n", "duplicate type parameter");
        reject("def f[T: i32](x: T) -> T:\n    return x\n", "bound must name a proto");
        reject("def f[T](x: T) -> T:\n    return x.unknown()\n", "requires a proto bound");
        reject("def f[T](x: T) -> T:\n    return x + x\n", "explicit proto operation");
        reject("def f[T](x: T) -> T:\n    return 1\n", "arbitrary return type");
        reject("def f[T](x: T) -> bool:\n    return not x\n", "explicit proto operation");
        reject("def f[T](x: T) -> None:\n    if x:\n        return\n", "condition requires bool");
        reject("def f[T](x: T) -> str:\n    return x[0]\n", "indexing requires");
        reject("def f[T](x: T) -> T:\n    return missing\n", "unknown local");
        reject("proto P:\n    def combine(self, other: Self) -> Self\ndef f[T: P, U](x: T, y: U) -> T:\n    return x.combine(y)\n", "not guaranteed by its proto contract");
        reject("proto P:\n    def value(self) -> i32\ndef inner[T: P](x: T) -> i32:\n    return x.value()\ndef outer[T](x: T) -> i32:\n    return inner(x)\n", "guaranteed by the caller");
        reject("struct Pair[T]:\n    first: T\ndef f[U](pair: Pair[U]) -> i32:\n    return pair.first.unknown()\n", "requires a proto bound");
        reject("struct Box[T]:\n    value: T\n    def invalid(self) -> None:\n        print(self.value)\n", "builtin on a type parameter");
        reject("proto P:\n    def valid(self) -> i32\ndef f[T: P](x: T) -> i32:\n    return x.unknown()\n", "not provided");
        reject("proto P:\n    def value(self) -> i32\nstruct S:\n    def value(self) -> i32:\n        return 1\n"
            "def f[T: P](x: T) -> i32:\n    return x.value()\ndef main() -> None:\n    print(f(S()))\n", "does not follow required proto");
        reject("def f() -> None:\n    x: i32 = 1\n    p: auto = &x\n", "requires unsafe");
        reject("def f(p: i32*) -> i32:\n    return *p\n", "requires unsafe");
        reject("def f() -> None:\n    x: i32 = 1\n    unsafe:\n        p: auto = &x\n    print(*p)\n", "requires unsafe");
        reject("def f() -> None:\n    unsafe:\n        x: auto = *1\n", "requires a pointer");
        reject("def f() -> None:\n    unsafe:\n        p: auto = &1\n", "integer type context");
        reject("def f() -> None:\n    x: str = \"a\"\n    unsafe:\n        p: auto = &x\n", "value type");
        reject("def f(p: i32*) -> None:\n    unsafe:\n        *p = True\n", "expected i32");
        require(lint_source("def f(p: i32*) -> None:\n    unsafe:\n        *p = 1\n").empty(), "unsafe/pointer operand lost lint reads");
        const auto lambdas = format_source(identity +
            "def f(x: i32) -> None:\n"
            "    times: auto = lambda x, y: x * y\n"
            "    a: i32 = times(x, x)\n"
            "    b: f64 = times(2.0, 3.0)\n"
            "    c: auto = (lambda x: identity(x))(a)\n"
            "    check: auto = lambda: assert(True)\n"
            "    check()\n"
            "    print(times(c, x))\n");
        require(format_source(lambdas) == lambdas, "lambda formatter is not idempotent");
        const auto inferred = analyze_source(lambdas);
        unsigned generated = 0;
        for (const auto& function : inferred.ast.functions())
            if (function.name.starts_with("$lambda")) ++generated;
        require(generated == 4, "lambda specialization was lost or duplicated");
        reject("def f() -> None:\n    a: auto = lambda x, x: x\n", "duplicate lambda parameter");
        const std::string captured = "def f(v: i64, label: str) -> None:\n"
            "    show: auto = lambda n: label * (v + n)\n"
            "    print(show(1))\n    print(show(2))\n";
        require(format_source(captured) == captured && lint_source(captured).empty(), "capture format or lint changed");
        (void)analyze_source("def f(ns: Array[i64, 3]) -> i64:\n    at: auto = lambda i: ns[i]\n    return at(1)\n");
        (void)analyze_source("def f(v: Buffer) -> u32:\n    a: auto = lambda: v.read(0)\n    return a()\n");
        reject("def f(v: Buffer) -> None:\n    a: auto = lambda: v.write(0, 1)\n    a()\n", "captures are read-only");
        reject("def f(p: i64*) -> None:\n    print((lambda: p)())\n", "cannot capture");
        reject("from std.concurrent import Executor\ndef f() -> None:\n    local: auto = Executor(mode=\"local\")\n"
               "    a: auto = lambda: local\n", "handles cannot be aliased");
        reject("def f() -> None:\n    a: auto = lambda: 1\n    b: auto = lambda: a()\n", "cannot capture another lambda");
        reject("struct Counter:\n    n: i64\n    def next(self) -> i64:\n        self.n = self.n + 1\n        return self.n\n"
               "def f(v: Counter) -> None:\n    a: auto = lambda: v.next()\n    print(a())\n", "captures are read-only");
        reject("def f(v: i64) -> None:\n    a: auto = lambda: v\n    print(a(9))\n", "lambda argument count");
        reject("def f(v: i64) -> None:\n    a: auto = lambda: v\n    b: auto = a\n", "only be called directly");
        reject("def f() -> None:\n    a: auto* = lambda: 1\n", "requires auto");
        reject("def f() -> None:\n    a: auto = lambda x: x\n    b: auto = a\n", "only be called directly");
        reject("def f() -> None:\n    a: auto = lambda x: x\n    a = 1\n", "cannot rebind");
        reject("def f() -> i64:\n    return lambda x: x\n", "direct call");
        reject("def f() -> None:\n    (lambda x: x)()\n", "lambda argument count");
        reject("def f() -> None:\n    (lambda x: x)(x=1)\n", "named arguments");
        reject("def f() -> None:\n    nested: auto = lambda x: (lambda y: y)(x)\n", "nested lambdas");
        reject("@extern(\"C\")\ndef external() -> i64\ndef f() -> None:\n    unsafe:\n"
               "        call: auto = lambda: external()\n        print(call())\n", "FFI call requires unsafe");
        reject("def f() -> None:\n    if True:\n        fn: auto = lambda: 1\n    print(fn())\n", "unknown function");
        std::cout << "generic and pointer frontend checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
