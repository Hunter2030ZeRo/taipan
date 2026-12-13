"""Exercise hosted std.random and std.time through native, ThinLTO and LLVM builds."""
from pathlib import Path
import subprocess
import sys
import tempfile


compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, text=True, timeout=60)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert "internal compiler error" not in result.stderr, result.stderr
    return result.stdout


program = """import std.random as rng
from std.random import randrange, randint
import std.time as clock
from std.time import monotonic_ns
from std.concurrent import Task, Executor

@no_alloc
def sample() -> i64:
    rng.seed(-42)
    return randint(-9223372036854775808, 9223372036854775807)

def check_random() -> None:
    initial: auto = rng.random()
    assert(initial >= 0.0 and initial < 1.0)
    rng.seed(7)
    a: f64 = rng.random()
    b: i64 = randrange(-99, 99, 3)
    rng.seed(7)
    assert(a == rng.random() and b == randrange(-99, 99, 3))
    assert(randint(-9223372036854775808, -9223372036854775808) == -9223372036854775808)
    assert(randint(9223372036854775807, 9223372036854775807) == 9223372036854775807)
    assert(randrange(1) == 0 and randrange(-5, -4) == -5)
    assert(rng.uniform(3.0, 3.0) == 3.0)
    for i in range(128):
        p: auto = rng.random()
        assert(p >= 0.0 and p < 1.0)
        x: auto = randrange(19, -12, -4)
        assert(x <= 19 and x > -12 and (19 - x) % 4 == 0)
        y: auto = randrange(9223372036854775807, -9223372036854775808, -9223372036854775808)
        assert(y == 9223372036854775807 or y == -1)
        u: auto = rng.uniform(1e308, -1e308)
        assert(u >= -1e308 and u <= 1e308)

def pause(seconds: f64) -> None:
    print(1)
    clock.sleep(seconds)
    print(3)

def mark() -> None:
    print(2)

def main() -> None:
    check_random()
    assert(clock.time() > 0.0 and clock.time_ns() > 0)
    assert(clock.process_time() >= 0.0 and clock.process_time_ns() >= 0)
    assert(clock.monotonic() >= 0.0 and clock.perf_counter() >= 0.0)
    start: i64 = monotonic_ns()
    clock.sleep(0.00025)
    assert(clock.perf_counter_ns() - start >= 250000)
    local: auto = Executor(mode="local")
    for seconds in [0.0, 0.002]:
        first: auto = Task(pause, seconds, executor=local)
        second: auto = Task(mark, executor=local)
        first.join()
        second.join()
    expected: auto = sample()
    worker: auto = Executor(mode="thread")
    left: auto = Task(sample, executor=worker)
    right: auto = Task(sample, executor=worker)
    assert(left.join() == expected)
    assert(right.join() == expected)
"""


with tempfile.TemporaryDirectory(prefix="random time ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("test.tp", "test.ll", "program")]
    # Both waits suspend without allocating. Verify the transitive effect as
    # well as the non-suspending clock query in the same namespace.
    for call in ("sleep(0.001)", "sleep_ms(1)"):
        source.write_text(f"""import std.time as clock
@no_alloc
def pause() -> None:
    clock.{call}

@no_alloc
def now() -> i64:
    return clock.monotonic_ns()

@no_alloc
def main() -> None:
    pause()
    assert(now() >= 0)
""")
        report = run(compiler, source, "--explain-memory")
        assert report.count("effects: allocate=0 suspend=1 spawn=0") == 2, report
        assert report.count("effects: allocate=0 suspend=0 spawn=0") == 1, report
    # Inspect suspension without performing descriptor I/O or blocking the test.
    source.write_text("""import std.concurrent as jobs
def wait_for_input(fd: i32) -> None:
    jobs.wait_readable(fd)

def give_way() -> None:
    jobs.yield_now()

def work() -> i32:
    return 42

def main() -> None:
    executor: auto = jobs.Executor(mode="local")
    task: auto = jobs.Task(work, executor=executor)
    assert(task.join() == 42)
""")
    report = run(compiler, source, "--explain-memory")
    assert report.count("suspend=1 spawn=0") == 2 and "suspend=1 spawn=1" in report, report
    source.write_text(program)
    expected = "1\n2\n3\n" * 2
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            assert run(binary) == expected
    link = [ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(compiler, source, "--emit-llvm", "-o", ir)
    for level in ("-O0", "-O3"):
        run(clang, level, *link)
        assert run(binary) == expected

    for statement, reason in (
        ("print(r.randint(x, 0))", "randint"),
        ("print(r.randrange(x, x))", "randrange"),
        ("print(r.randrange(0, x, x - 1))", "step"),
        ("t.sleep(-f64(x))", "sleep"),
        ("t.sleep(f64(x) / 0.0)", "sleep"),
        ("t.sleep(0.0 / f64(x - 1))", "sleep"),
        ("t.sleep(1e30 * f64(x))", "sleep"),
    ):
        source.write_text(f"""import std.time as t
import std.random as r

def check(x: i64) -> None:
    {statement}

def main() -> None:
    check(1)
""")
        run(compiler, source, "--emit-llvm", "-o", ir)
        run(clang, "-O3", *link)
        run(binary, error=reason)

    if embedded:
        for line, absent in (
            ("t.sleep(0.0)", ("__taipan_random_",)),
            ("r.seed(42)", ("__taipan_time_", "__taipan_sleep_ms")),
            ("return", ("__taipan_time_", "__taipan_random_")),
        ):
            source.write_text("import std.random as r\nimport std.time as t\ndef main() -> None:\n    " + line + "\n")
            run(compiler, source, "-o", binary)
            run(binary)
            symbols = run("nm", binary)
            for unused in (*absent, "__taipan_task_", "__taipan_executor_", "swapcontext", "pthread_create"):
                assert unused not in symbols, symbols
            assert "libm.so" not in run("readelf", "-d", binary)
