#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <map>
#include <stdexcept>

using namespace taipan;
namespace {
struct Files {
    std::map<std::string, std::string> text;
    ModuleOptions options() const {
        return {"/memory/main.tp", [this](const ModuleRequest& request) -> ModuleSource {
            if (!text.contains(request.module)) throw DiagnosticError(DiagnosticKind::Semantic, "missing module " + request.module, request.span);
            return {"/memory/" + request.module + ".tp", text.at(request.module)};
        }};
    }
};
void reject(const Files& files, const std::string& source, std::string_view message, std::string_view path = "/memory/main.tp") {
    try { (void)analyze_source(source, {}, files.options()); }
    catch (const DiagnosticError& error) {
        if (std::string_view(error.what()).find(message) != std::string_view::npos && error.location
            && error.location->path == path && error.location->line > 0 && error.location->column > 0) return;
        throw std::runtime_error(std::string("unexpected diagnostic: ") + error.what());
    }
    throw std::runtime_error("invalid module program accepted");
}
}
int main() {
    try {
        Files files{{{"geometry", "proto Value:\n    def value(self) -> i32\n@follows(Value)\nstruct Point:\n    x: i32\n    def value(self) -> i32:\n        return self.x\ndef identity[T](x: T) -> T:\n    return x\nenum Result[T]:\n    Some(value: T)\n    Empty\n"},
                     {"left", "from geometry import Point\ndef make() -> Point:\n    return Point(1)\n"},
                     {"right", "from geometry import Point\ndef make() -> Point:\n    return Point(2)\n"},
                     {"pkg.tools", "def value() -> i32:\n    return 3\n"}}};
        const std::string source = "import geometry as geo\nfrom geometry import (Point as P, identity,)\nimport left, right\nimport pkg.tools\ndef f() -> i32:\n    a: P = left.make()\n    b: geo.Point = right.make()\n    result: geo.Result[i32] = geo.Result.Some(identity(a.value()))\n    match result:\n        case geo.Result.Some(value):\n            return value + b.value() + pkg.tools.value()\n        case geo.Result.Empty:\n            return 0\n";
        const auto result = analyze_source(source, {}, files.options());
        if (result.sources.files.size() != 5) throw std::runtime_error("diamond import duplicated a source module");
        std::optional<TypeId> point;
        for (const auto& [id, variable] : result.semantics.variables) {
            const auto* declaration = std::get_if<AstVariableStmt>(&result.ast.stmt(id).kind);
            if (declaration && (declaration->name == "a" || declaration->name == "b")) {
                if (point && *point != variable.type) throw std::runtime_error("one imported type acquired multiple identities");
                point = variable.type;
            }
        }
        (void)analyze_source("import geometry\nstruct Holder:\n    value: i32\ndef f(geometry: Holder) -> i32:\n    return geometry.value\n", {}, files.options());
        // Compile-time declarations run in dependency order, while ordinary
        // declarations keep their original module and function identities.
        Files extents{{{"base", "comptime N: i64 = 1\ndef twice(n: i64) -> i64:\n    return n * 2\n"},
                       {"shape", R"(import base
comptime N: auto = base.twice(base.N)
def first[T, comptime Count: i64](items: Array[T, Count]) -> T:
    comptime:
        assert(Count > 0)
    return items[0]
)"}}};
        (void)analyze_source(R"(import shape as s
from base import N as one
comptime N: auto = s.N + one
comptime:
    assert(N == 3)
def f() -> i32:
    items: Array[i32, N - one] = [1, 2]
    return s.first[i32, s.N](items) + s.first[i32, one * 2](items)
)", {}, extents.options());
        reject(extents, "from shape import N\ncomptime N: i64 = 5\n", "conflicting");
        extents.text["data"] = R"(struct Point:
    x: i64
comptime points: auto = [Point(2)]
comptime lengths: auto = [2]
)";
        (void)analyze_source(R"(import data
from data import points
from shape import N, first
def f() -> i64:
    comptime N: i64 = 1
    a: Array[i64, 2] = [data.points[0].x, points[0].x]
    return first[i64, N]([4]) + first[i64, data.lengths[0]](a)
)", {}, extents.options());
        reject(extents, "from shape import N, first\ndef f(N: i64) -> i32:\n    return first[i32, N]([1, 2])\n", "compile-time value");
        reject(extents, "import data, shape\ndef f() -> i32:\n    return shape.first[i32, data.lengths[0]*]([1, 2])\n", "pointer type");
        (void)analyze_source("struct P:\n    value: i64\ndef f() -> i64:\n    return points[0].value\ncomptime points: auto = [P(1)]\n");
        reject(files, "import geometry\ndef f() -> None:\n    geometry.missing()\n", "no member");
        reject(files, "from geometry import Missing\n", "has no member");
        reject(files, "import geometry as a\nimport left as a\n", "conflicting");
        reject(files, "import geometry\ndef f() -> None:\n    print(geometry)\n", "namespace cannot");
        Files jobs{{{"jobs", R"(from std.concurrent import Task, Executor
def work() -> i32:
    return 7
def submit() -> i32:
    pool: auto = Executor(mode="local")
    job: auto = Task(work, executor=pool)
    return job.join()
)"},
                    {"jobs.extra", "def extra() -> None:\n    return\n"}}};
        const auto queued = analyze_source("import jobs\ndef f() -> i32:\n    return jobs.submit()\n", {}, jobs.options());
        if (queued.semantics.task_joins.size() != 1) throw std::runtime_error("lost imported module's Task.join()");
        reject(jobs, "import jobs\ndef f() -> None:\n    pool: auto = Executor(mode=\"local\")\n", "std.concurrent");
        reject(jobs, "import std.concurrent as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(jobs, "import std.time as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(jobs, "import std.math as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(jobs, "import std.statistics as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(files, "from std.statistics import mean\ndef f() -> f64:\n    return mean([])\n", "non-empty");
        reject(files, "from std.statistics import mean\ndef f() -> f64:\n    return mean([True])\n", "numeric");
        reject(files, "from std.statistics import stdev\ndef f() -> f64:\n    return stdev([2])\n", "at least two");
        reject(files, "from std.statistics import variance\ndef f() -> f64:\n    return variance(3)\n", "Array");
        reject(jobs, "import std.bits as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(files, "from std.bits import count_ones\ndef f() -> i32:\n    return count_ones(2)\n", "expected i32");
        reject(files, "import std.bits as b\ndef f(x: i16) -> i64:\n    return b.reverse_bits(x)\n", "expected i64");
        (void)analyze_source(R"(import std.bits
from std.bits import rotate_right as rotate

@no_alloc
def transform(x: u16, distance: isize) -> u16:
    return rotate(std.bits.swap_bytes(x), distance)
)");
        // Standard modules also type-check in a frontend-only host.
        (void)analyze_source(R"(import std.fs
import std.path as p
import std.random as r
from std.io import write_line as line
from std.time import sleep

def show(name: str, n: i16) -> Result[None, i32]:
    r.seed(n)
    sleep(r.uniform(0, 0.001))
    path: auto = p.join("a", "b", name)
    assert(p.is_absolute(path) == False)
    text: auto = try std.fs.read_text(path)
    return line(text)
)");
        reject(jobs, "import std.fs as jobs\nimport jobs.extra\n", "cannot extend standard module");
        reject(files, "import std.path as p\ndef f() -> str:\n    return p.join(\"a\")\n", "argument count");
        reject(files, "import std.fs as fs\ndef f() -> bool:\n    return fs.exists(1)\n", "str");
        reject(files, "from std.io import read_line\ndef f() -> str:\n    return read_line()\n", "expected str");
        reject(files, "from std.io import write\ndef f() -> None:\n    write(True)\n", "str");
        reject(files, "import std.random as r\ndef f() -> i64:\n    return r.randrange(1, 4, 0)\n", "step");
        reject(files, "import std.random as r\ndef f() -> i64:\n    return r.randrange(0)\n", "empty range");
        reject(files, "import std.random as r\ndef f() -> i64:\n    return r.randint(2, 1)\n", "empty range");
        reject(files, "import std.random as r\ndef f() -> None:\n    r.seed(1.2)\n", "integer");
        reject(files, "import std.time as t\ndef f() -> None:\n    t.sleep(-0.1)\n", "nonnegative");
        reject(files, "import std.time as t\ndef f() -> None:\n    t.sleep(True)\n", "number");
        // Embedded numeric modules work without a module resolver or LLVM.
        (void)analyze_source(R"(import std.math
import std.time
from std.statistics import mean as average
from std.math import pi as angle, floor

def compute(n: u16) -> i64:
    std.time.sleep_ms(0)
    x: f32 = angle
    result: f64 = std.math.sqrt(n) + std.math.sin(x)
    assert(std.math.isfinite(result))
    assert(std.math.isclose(average([1, 2, 3]), 2, abs_tol=0.0))
    return floor(result)
)");
        reject(files, "from std.math import missing\n", "has no member");
        reject(files, "import std.math as m\ndef f() -> f64:\n    return m.sin(False)\n", "numeric");
        reject(files, "import std.math as m\ndef f() -> i64:\n    return m.sqrt(2)\n", "expected i64");
        jobs.text["jobs"] = "def f() -> None:\n    pool: auto = Executor(mode=\"local\")\n";
        reject(jobs, "from std.concurrent import Executor\nimport jobs\n", "std.concurrent", "/memory/jobs.tp");
        Files cycle{{{"a", "import b\n"}, {"b", "import a\n"}}};
        reject(cycle, "import a\n", "cyclic module import", "/memory/b.tp");
        Files invalid{{{"bad", "def f() -> i32:\n    return True\n"}}};
        reject(invalid, "import bad\n", "expected i32", "/memory/bad.tp");
        invalid.text["bad"] = "def f() -> i32:\n    return (1\n";
        reject(invalid, "import bad\n", "unclosed delimiter", "/memory/bad.tp");
        Files tests{{{"helper", "@test\ndef imported_case() -> None:\n    assert(True)\n"}}};
        const auto list = discover_tests("import helper\n@test\ndef root_case() -> None:\n    assert(True)\n", {}, tests.options());
        if (list.size() != 1 || list[0].name != "root_case") throw std::runtime_error("test discovery duplicated dependency cases");
        if (!lint_source("import helper\ndef f(x: i32) -> i32:\n    return x\n", {}, tests.options()).empty()) throw std::runtime_error("imported lint scope leaked");
        const auto formatted = format_source(source);
        if (format_source(formatted) != formatted) throw std::runtime_error("module formatting unstable");
        (void)analyze_source(formatted, {}, files.options());
        std::cout << "module namespaces, from/aliases, diamond identities, generics/proto/enum, diagnostics, scopes and formatting passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
