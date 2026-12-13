#pragma once
#include "taipan/tools.hpp"
#include <stdexcept>
#include <string>

inline void test_lint_cases() {
    using taipan::lint_source;
    const auto warnings = lint_source(R"(def read() -> Result[i32, str]:
    return Result.Err("missing")
def check(n: i32, text: str, ready: bool) -> bool:
    n = n
    text.strip().upper()
    n + 1
    read()
    return ready == False
)");
    if (warnings.size() != 5 || warnings[0].code != "TP1003" || warnings[1].code != "TP1004"
        || warnings[2].code != "TP1004" || warnings[3].code != "TP1006" || warnings[4].code != "TP1005"
        || !warnings[0].location || warnings[0].location->line != 4 || warnings[0].location->column != 5
        || !warnings[1].message.contains("immutable") || !warnings[3].message.contains("match")
        || !warnings[4].message.contains("'not ready'"))
        throw std::runtime_error("expected ordered, actionable lint diagnostics at the original source locations");

    const auto comparisons = lint_source(R"(def f(ready: bool) -> None:
    ready == True
    print(False != ready)
    print(True != ready)
)");
    if (comparisons.size() != 3 || comparisons[0].code != "TP1004"
        || !comparisons[1].message.contains("'ready'") || !comparisons[2].message.contains("'not ready'"))
        throw std::runtime_error("reversed bool comparison or duplicate discarded-value warning");

    if (!lint_source(R"(def effect() -> str:
    print(1)
    return "text"
def read() -> Result[i32, str]:
    return Result.Ok(42)
def f() -> Result[i32, str]:
    text: str = "hello"
    text = text.strip()
    effect().upper()
    len(effect())
    text.replace(effect(), "ok")
    vec: auto = Vec[i32]()
    vec.append(1)
    vec.pop()
    try read()
    return read()
)").empty()) throw std::runtime_error("side effects, handled errors or valid reassignments flagged");

    if (!lint_source(R"(enum Result[T, E]:
    Ok(value: T)
    Err(error: E)
def read() -> Result[i32, str]:
    return Result.Ok(42)
def f() -> None:
    read()
)").empty()) throw std::runtime_error("user-defined Result treated as a standard Result");

    const auto generic = lint_source(R"(def identity[T](x: T) -> T:
    x = x
    return x
def f() -> None:
    print(identity[i32](1))
    print(identity[i64](2))
)");
    if (generic.size() != 1 || generic.front().code != "TP1003")
        throw std::runtime_error("generic instances did not share a single lint diagnostic");
}
