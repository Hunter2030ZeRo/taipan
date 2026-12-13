#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

using namespace taipan;
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
const std::string imports = "from std.concurrent import Task, Executor\n";
void reject_program(const std::string& source, std::string_view message) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        require(std::string_view(error.what()).find(message) != std::string_view::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid Task diagnostic span");
        return;
    }
    throw std::runtime_error("invalid Task source accepted: " + source);
}
void reject(const std::string& source, std::string_view message) {
    reject_program(imports + source, message);
}
const std::string worker = "def calculate(value: i64) -> i64:\n    return value + 1\n";
const std::string header = worker + "def main() -> None:\n    pool: auto = Executor(mode=\"pool\", workers=2)\n";
}

int main() {
    try {
        const auto result = analyze_source(imports + worker + R"(def exercise(workers: i64, flag: bool) -> None:
    pool: auto = Executor(mode="pool", workers=workers)
    local: auto = Executor(mode="local")
    thread: auto = Executor(mode="thread")
    first: auto = Task(calculate, 10, executor=pool)
    Task(calculate, 20, executor=pool)
    if flag:
        Task(calculate, 30, executor=local)
    for value in range(2):
        Task(calculate, value, executor=thread)
)");
        require(result.semantics.executors.size() == 3, "wrong executor count");
        require(result.semantics.tasks.size() == 4, "wrong task count");
        for (const auto& [id, task] : result.semantics.tasks) {
            require(task.arguments.size() == 1, "callable or executor leaked into Task arguments");
            require(result.ast.function(task.function).name == "calculate", "wrong Task target");
            require(result.semantics.expressions.at(task.executor).type == result.semantics.types.executor(), "wrong executor type");
            const auto& handle = result.semantics.types.get(result.semantics.expressions.at(id).type);
            require(handle.kind == TypeKind::Task && handle.result == result.semantics.types.i64(), "wrong Task result type");
            const auto& call = std::get<AstCallExpr>(result.ast.expr(id).kind);
            require(!result.semantics.expressions.at(call.callee).function, "Task treated as a synchronous call");
        }
        for (const auto* scalar : {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "bool", "char"}) {
            const auto value = std::string(scalar) == "bool" ? "True" : std::string(scalar) == "char" ? "'a'" : "1";
            const auto joined = analyze_source(imports + "def work(value: " + scalar + ") -> " + scalar + ":\n    return value\ndef main() -> None:\n    executor: auto = Executor(mode=\"local\")\n    job: auto = Task(work, " + value + ", executor=executor)\n    result: auto = job.join()\n");
            require(joined.semantics.task_joins.size() == 1, "missing Task join");
            const auto [call, receiver] = *joined.semantics.task_joins.begin();
            const auto& handle = joined.semantics.expressions.at(receiver);
            require(handle.symbol.has_value() && joined.semantics.types.get(handle.type).kind == TypeKind::Task, "join receiver lost its handle binding");
            require(joined.semantics.types.name(joined.semantics.expressions.at(call).type) == scalar, "wrong inferred scalar join result");
        }
        (void)analyze_source(imports + "def work() -> None:\n    return\ndef main() -> None:\n    mode: str = \"local\"\n    executor: auto = Executor(mode=mode)\n    job: auto = Task(work, executor=executor)\n    job.join()\n");
        (void)analyze_source("def Executor(value: i64) -> i64:\n    return value\ndef Task(value: i64) -> i64:\n    return value\ndef main() -> None:\n    print(Executor(Task(2)))\n");
        (void)analyze_source("struct Executor:\n    value: i64\nstruct Task:\n    value: i64\ndef main() -> None:\n    item: auto = Executor(2)\n    task: auto = Task(item.value)\n");
        const auto custom = analyze_source("import std.concurrent as jobs\nstruct Task:\n    value: i32\n    def join(self) -> i32:\n        return self.value\ndef f() -> i32:\n    item: auto = Task(7)\n    return item.join()\n");
        require(custom.semantics.task_joins.empty(), "ordinary struct join was treated as a Task operation");
        const ModuleOptions modules{"/memory/main.tp", [&](const ModuleRequest& request) {
            require(request.module == "jobs", "standard module reached host resolver");
            return ModuleSource{"/memory/jobs.tp", worker};
        }};
        for (const auto* import : {"import jobs", "from jobs import calculate"}) {
            const auto callable = std::string(import).starts_with("from") ? "calculate" : "jobs.calculate";
            const auto imported = analyze_source(imports + import + "\ndef main() -> None:\n    pool: auto = Executor(mode=\"pool\", workers=2)\n    Task(" + callable + ", 3, executor=pool)\n", {}, modules);
            require(imported.semantics.tasks.size() == 1, "imported Task function was not resolved");
            require(imported.sources.files.size() == 2, "embedded module introduced a filesystem dependency");
        }

        const auto names = analyze_source(R"(import std.concurrent
import std.concurrent as jobs
from std.concurrent import Task as Submit, Executor as Pool
def calculate(value: i64) -> i64:
    return value + 1
def combine() -> i64:
    a: auto = std.concurrent.Executor(mode="local")
    b: auto = jobs.Executor(mode="thread")
    c: auto = Pool(mode="pool", workers=2)
    x: auto = std.concurrent.Task(calculate, 1, executor=a)
    y: auto = jobs.Task(calculate, 2, executor=b)
    z: auto = Submit(calculate, 3, executor=c)
    return x.join() + y.join() + z.join()
)");
        require(names.semantics.task_joins.size() == 3, "qualified or aliased Task join missing");
        (void)analyze_source(R"(import std.concurrent as io
from std.concurrent import yield_now as pause
import std.time as clock
def echo(fd: i32) -> i32:
    pause()
    io.wait_readable(fd)
    value: auto = io.read_byte(fd)
    clock.sleep_ms(1)
    io.wait_writable(fd)
    io.write_byte(fd, u8(value))
    return value
)");
        reject_program("def f() -> None:\n    yield_now()\n", "unknown function");
        const auto timers = analyze_source(R"(import std.time, std.concurrent
import std.time
from std.time import sleep_ms as wait
def sleep_ms(value: i64) -> i64:
    return value
def f() -> None:
    std.time.sleep_ms(sleep_ms(1))
    std.concurrent.yield_now()
    wait(0)
    std.time.sleep(0.001)
)", {}, modules);
        require(timers.sources.files.size() == 1, "std.time required the host resolver");
        reject_program("import std.timer as clock\n", "use std.time");
        reject_program("from std.timer import sleep_ms\n", "use std.time");
        reject_program("import std.time as t\ndef f(ms: i32) -> None:\n    t.sleep_ms(ms)\n", "expected i64");
        reject_program("from std.time import sleep_ms\ndef f() -> None:\n    sleep_ms(-1)\n", "must not be negative");
        reject_program("from std.time import sleep_ms\ndef f() -> None:\n    sleep_ms()\n", "incorrect argument count for sleep_ms");
        reject_program("import std.time\ndef f() -> None:\n    std.time.sleep_ms(True)\n", "expected i64");
        reject_program("def f() -> None:\n    sleep_ms(1)\n", "import it from std.time");
        reject_program("from std.concurrent import sleep_ms\n", "import it from std.time");
        reject_program("import std.concurrent as io\ndef f() -> None:\n    io.sleep_ms(1)\n", "import it from std.time");
        reject_program("from std.time import Task\n", "has no member");
        reject_program("import std.time as io\nimport std.concurrent as io\n", "conflicting module/import binding");
        reject_program("from std.time import sleep_ms\ndef sleep_ms() -> None:\n    return\n", "conflicting module/import binding");
        reject_program("from std.concurrent import wait_readable\ndef f() -> None:\n    wait_readable(-1)\n", "file descriptor");
        reject_program("from std.concurrent import read_byte\ndef f() -> None:\n    read_byte()\n", "incorrect argument count");
        reject_program("from std.concurrent import yield_now\ndef f() -> None:\n    yield_now(1)\n", "incorrect argument count");
        reject_program("from std.concurrent import write_byte\ndef f() -> None:\n    write_byte(1, 256)\n", "u8");
        reject_program(header, "std.concurrent");
        reject_program("from std.concurrent import Executor\n" + header + "    Task(calculate, 1, executor=pool)\n", "std.concurrent");
        reject_program("import std.concurrent as jobs\n" + header, "std.concurrent");
        reject_program("from std.concurrent import Missing\n", "has no member");
        reject_program(imports + "struct Executor:\n    value: i32\n", "conflicting module/import binding");
        reject_program("import std.concurrent as jobs\ndef f() -> None:\n    jobs.Missing()\n", "no member");
        const auto submitted = header + "    job: auto = Task(calculate, 1, executor=pool)\n";
        reject(submitted + "    job.join(1)\n", "takes no arguments");
        reject(submitted + "    job.join(timeout=1)\n", "takes no arguments");
        reject(submitted + "    job.wait()\n", "unknown Task method");
        reject(submitted + "    value: bool = job.join()\n", "expected bool");
        reject(header + "    Task(calculate, 1, executor=pool).join()\n", "local Task binding");
        reject(header + "    pool.join()\n", "unknown struct method");
        reject("def work() -> None:\n    return\n" + header + "    job: auto = Task(work, executor=pool)\n    output: auto = job.join()\n", "auto initializer must produce a value");

        reject("def main() -> None:\n    Executor(mode=\"local\")\n", "fresh auto local");
        reject("def main() -> None:\n    print(Executor(mode=\"local\"))\n", "print requires");
        reject("def main() -> None:\n    executor: auto = Executor()\n", "explicit mode");
        reject("def main() -> None:\n    executor: auto = Executor(\"local\")\n", "named mode");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"other\")\n", "local, pool or thread");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"pool\")\n", "explicit workers");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"local\", workers=2)\n", "only supported for a pool");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"thread\", workers=2)\n", "only supported for a pool");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"pool\", workers=0)\n", "must be positive");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"pool\", workers=-1)\n", "must be positive");
        reject("def f(mode: str) -> None:\n    executor: auto = Executor(mode=mode)\n", "compile-time string");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"local\", mode=\"local\")\n", "duplicate Executor mode");
        reject("def main() -> None:\n    executor: auto = Executor(mode=\"pool\", workers=2, workers=3)\n", "duplicate Executor workers");
        reject(header + "    other: auto = pool\n", "cannot be aliased");
        reject(header + "    pool = Executor(mode=\"local\")\n", "cannot be reassigned");
        reject(header + "    task: auto = Task(calculate, 10, executor=pool)\n    other: auto = task\n", "cannot be aliased");
        reject(header + "    task: auto = Task(calculate, 10, executor=pool)\n    task = Task(calculate, 20, executor=pool)\n", "cannot be reassigned");
        reject(header + "    Task(calculate, 10)\n", "explicit executor");
        reject(header + "    Task(calculate, 10, executor=Executor(mode=\"local\"))\n", "live Executor local");
        reject(header + "    Task(calculate, executor=pool)\n", "incorrect argument count");
        reject(header + "    Task(calculate, 10, executor=pool, executor=pool)\n", "duplicate Task executor");
        reject(header + "    Task(calculate, value=10, executor=pool)\n", "only accepts executor");
        reject(header + "    Task(calculate(10), executor=pool)\n", "direct non-generic");
        reject(header + "    Task(print, 10, executor=pool)\n", "direct non-generic");
        reject(header + "    print(Task(calculate, 10, executor=pool))\n", "print requires");
        reject(header + "    print(pool)\n", "print requires");
        reject(header + "    unsafe:\n        pointer: auto = &pool\n", "cannot be aliased");
        reject(header + "    pool: i64 = 2\n", "duplicate local");
        reject(worker + "def main() -> None:\n    if True:\n        pool: auto = Executor(mode=\"local\")\n    Task(calculate, 10, executor=pool)\n", "live Executor local");
        reject("def f() -> Executor:\n    return Executor(mode=\"local\")\n", "unknown type");
        reject("def f(value: Executor) -> None:\n    return\n", "unknown type");
        reject("struct Box:\n    value: Executor\n", "unknown type");
        const auto captures = analyze_source(imports + R"(struct Payload:
    data: Buffer
    label: str
struct Packet:
    payload: Payload
    code: i32
def inspect(data: Buffer, text: str, packet: Packet) -> None:
    print(data.read(0))
    print(text)
    print(packet.payload.data.length())
def submit(packet: Packet) -> None:
    pool: auto = Executor(mode="pool", workers=2)
    Task(inspect, packet.payload.data, "hello", packet, executor=pool)
    Task(inspect, Buffer(2), packet.payload.label, packet, executor=pool)
)");
        require(captures.semantics.tasks.size() == 2, "read-only Task captures missing");
        for (const auto& parameter : captures.semantics.functions.front().parameters)
            require(parameter.access == AccessMode::Let, "managed Task parameters must be read-only");
        for (const auto* type : {"i64*", "Slice[i64]", "Array[i64, 1]", "Optional[i64]"})
            reject("def work(value: " + std::string(type) + ") -> None:\n    return\ndef submit(value: " + type + ") -> None:\n    pool: auto = Executor(mode=\"local\")\n    Task(work, value, executor=pool)\n", "unsupported Task capture type");
        reject("def work() -> str:\n    return \"text\"\ndef main() -> None:\n    pool: auto = Executor(mode=\"local\")\n    Task(work, executor=pool)\n", "must return a scalar or None");
        reject("def change(data: Buffer) -> None:\n    data.write(0, 1)\n" + header
            + "    Task(change, Buffer(1), executor=pool)\n", "mutable capture access");
        reject(R"(struct Box:
    data: Buffer
def change(data: Buffer) -> None:
    data.write(0, 2)
def work(box: Box) -> None:
    change(box.data)
def submit(box: Box) -> None:
    thread: auto = Executor(mode="thread")
    Task(work, box, executor=thread)
)", "mutable capture access");
        const std::string native = R"(@resource(release)
struct Handle:
    id: i32
def release(value: Handle) -> None:
    return
struct Wrapped:
    handle: Handle
)";
        for (const auto* type : {"Handle", "Wrapped"})
            reject(native + "def work(value: " + type + ") -> None:\n    return\ndef submit(value: " + type
                + ") -> None:\n    pool: auto = Executor(mode=\"local\")\n    Task(work, value, executor=pool)\n", "unsupported Task capture type");
        reject("def work[T](value: T) -> T:\n    return value\ndef main() -> None:\n    pool: auto = Executor(mode=\"local\")\n    Task(work, 1, executor=pool)\n", "direct non-generic");
        reject("def __taipan_executor_create() -> None:\n    return\ndef main() -> None:\n    pool: auto = Executor(mode=\"local\")\n", "runtime symbol conflicts");
        const std::string formatting = imports + "def main()->None:\n  pool:auto=Executor(mode=\"pool\",workers=2)\n";
        require(format_source(format_source(formatting)) == format_source(formatting), "Executor formatting is unstable");
        std::cout << "Executor configuration, Task signatures, scoped handles and diagnostics passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
