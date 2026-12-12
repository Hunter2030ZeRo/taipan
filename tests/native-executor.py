"""std.concurrent execution, explicit and scoped joins, host threads and dependency isolation."""
from pathlib import Path
import os
import re
import resource
import subprocess
import sys
import tempfile


compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None, timeout=120):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=timeout,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains.encode() in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


AUDIT = r'''
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_t caller, identities[3][2];
static int counts[64], arrivals[3], evaluations, scalars, released;

static void fail(const char *message) {
    fputs(message, stderr);
    abort();
}

void audit_begin(void) { caller = pthread_self(); }

/* Both endpoints wait for replies. A recursive "run another task" fallback
   without resumable continuations deadlocks on the first acknowledgment. */
static int ends[4];
void open_streams(void) {
    if (pipe(ends) || pipe(ends + 2)) fail("pipe failed\n");
    for (int i = 0; i < 4; ++i) {
        int flags = fcntl(ends[i], F_GETFL);
        if (flags < 0 || fcntl(ends[i], F_SETFL, flags | O_NONBLOCK)) fail("fcntl failed\n");
    }
}
int32_t stream_fd(int32_t slot) { return ends[slot]; }
void close_streams(void) {
    for (int i = 0; i < 4; ++i) if (close(ends[i])) fail("close failed\n");
}

void audit_record(int32_t slot) {
    if (slot < 0 || slot >= 64) fail("invalid task record slot\n");
    pthread_mutex_lock(&lock);
    ++counts[slot];
    pthread_mutex_unlock(&lock);
}

void audit_expect(int32_t slot, int32_t expected) {
    pthread_mutex_lock(&lock);
    const int actual = counts[slot];
    pthread_mutex_unlock(&lock);
    if (actual != expected) {
        fprintf(stderr, "task slot %d expected %d, got %d\n", slot, expected, actual);
        abort();
    }
}

void audit_local(int32_t slot) {
    if (!pthread_equal(caller, pthread_self())) fail("local executor created a worker\n");
    audit_record(slot);
}

/* A bounded barrier proves both submissions precede scope cleanup. A compiler
   that joins a Task temporary at statement end fails instead of hanging CTest. */
void audit_parallel(int32_t group, int32_t member) {
    if (group < 0 || group >= 3 || member < 0 || member >= 2)
        fail("invalid parallel probe\n");
    if (pthread_equal(caller, pthread_self())) fail("parallel task ran on caller\n");
    struct timespec deadline;
    if (clock_gettime(CLOCK_REALTIME, &deadline)) fail("clock failed\n");
    deadline.tv_sec += 8;
    pthread_mutex_lock(&lock);
    identities[group][member] = pthread_self();
    ++arrivals[group];
    pthread_cond_broadcast(&changed);
    while (arrivals[group] < 2) {
        const int error = pthread_cond_timedwait(&changed, &lock, &deadline);
        if (error == ETIMEDOUT) fail("tasks serialized before scope exit\n");
        if (error) fail("task barrier failed\n");
    }
    pthread_mutex_unlock(&lock);
    audit_record(group * 2 + member);
}

void audit_phase(int32_t group) {
    if (arrivals[group] != 2 || pthread_equal(identities[group][0], identities[group][1]))
        fail("parallel phase did not use two distinct threads\n");
    if (group == 1) {
        for (int i = 0; i < 2; ++i)
            if (!pthread_equal(identities[1][i], identities[0][0]) &&
                !pthread_equal(identities[1][i], identities[0][1]))
                fail("shared pool replaced its worker threads\n");
    }
}

int32_t audit_argument(int32_t value) {
    ++evaluations;
    return value;
}

void audit_scalars(int8_t signed_byte, uint64_t wide, uint8_t flag,
                   uint32_t glyph, float small, double large) {
    if (signed_byte != -101 || wide != UINT64_C(18446744073709551615) ||
        !flag || glyph != 44032 || small != 1.25f || large != -9.5)
        fail("task scalar capture changed\n");
    pthread_mutex_lock(&lock);
    ++scalars;
    pthread_mutex_unlock(&lock);
}

void audit_release(int32_t slot) {
    audit_expect(slot, 1);
    ++released;
}

#ifdef TAIPAN_AUDIT_ALLOCATIONS
static void *pointers[4096];
static size_t allocations;
static size_t allocation_mark;
static unsigned threads_created;
static pthread_mutex_t allocation_lock = PTHREAD_MUTEX_INITIALIZER;
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void __real_free(void *pointer);
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

static void *allocated(void *pointer) {
    if (pointer) {
        pthread_mutex_lock(&allocation_lock);
        if (allocations == 4096) fail("allocation log full\n");
        pointers[allocations++] = pointer;
        pthread_mutex_unlock(&allocation_lock);
    }
    return pointer;
}
void *__wrap_malloc(size_t size) { return allocated(__real_malloc(size)); }
void *__wrap_calloc(size_t count, size_t size) { return allocated(__real_calloc(count, size)); }
void __wrap_free(void *pointer) {
    if (!pointer) return;
    pthread_mutex_lock(&allocation_lock);
    for (size_t i = 0; i < allocations; ++i) {
        if (pointers[i] != pointer) continue;
        pointers[i] = pointers[--allocations];
        pthread_mutex_unlock(&allocation_lock);
        __real_free(pointer);
        return;
    }
    fail("invalid or duplicate runtime allocation release\n");
}
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
                         void *(*entry)(void *), void *context) {
    const int error = __real_pthread_create(thread, attributes, entry, context);
    if (!error) {
        pthread_mutex_lock(&allocation_lock);
        ++threads_created;
        pthread_mutex_unlock(&allocation_lock);
    }
    return error;
}
#endif

void audit_memory_zero(void) {
#ifdef TAIPAN_AUDIT_ALLOCATIONS
    pthread_mutex_lock(&allocation_lock);
    const size_t live = allocations;
    pthread_mutex_unlock(&allocation_lock);
    if (live) {
        fprintf(stderr, "%zu runtime allocations survived scope exit\n", live);
        abort();
    }
#endif
}

void audit_memory_mark(void) {
#ifdef TAIPAN_AUDIT_ALLOCATIONS
    pthread_mutex_lock(&allocation_lock);
    allocation_mark = allocations;
    pthread_mutex_unlock(&allocation_lock);
#endif
}

void audit_memory_same(void) {
#ifdef TAIPAN_AUDIT_ALLOCATIONS
    pthread_mutex_lock(&allocation_lock);
    if (allocations != allocation_mark) fail("completed tasks accumulated in a shared executor\n");
    pthread_mutex_unlock(&allocation_lock);
#endif
}

void audit_finish(void) {
    for (int slot = 0; slot < 6; ++slot) audit_expect(slot, 1);
    audit_expect(10, 1);
    audit_expect(11, 1);
    audit_expect(12, 1);
    audit_expect(13, 1);
    audit_expect(14, 1);
    audit_expect(15, 1);
    audit_expect(20, 128);
    audit_expect(21, 4);
    audit_expect(22, 3);
    audit_expect(23, 2);
    audit_expect(30, 1);
    audit_expect(31, 1);
    audit_expect(40, 1);
    audit_expect(41, 4);
    audit_expect(42, 1);
    audit_expect(43, 1);
    audit_expect(44, 1);
    audit_expect(45, 1);
    audit_expect(46, 1);
    audit_expect(47, 1);
    audit_expect(48, 1);
    audit_expect(51, 1);
    audit_expect(52, 0);
    audit_expect(60, 32);
    audit_expect(61, 32);
    if (evaluations != 1 || scalars != 1 || released != 1)
        fail("capture evaluation or resource cleanup count mismatch\n");
#ifdef TAIPAN_AUDIT_ALLOCATIONS
    /* Three two-worker pools and two dedicated task threads. */
    if (threads_created != 8) fail("executor did not respect configured worker counts\n");
#endif
    audit_memory_zero();
}
'''

CONCURRENT = 'from std.concurrent import Task, Executor\n\n'

PROGRAM = CONCURRENT + '''import std.concurrent as io
from std.concurrent import read_byte, write_byte
import std.timer as clock
@extern("C")
def open_streams() -> None
@extern("C")
def stream_fd(slot: i32) -> i32
@extern("C")
def close_streams() -> None
@extern("C")
def audit_begin() -> None
@extern("C")
def audit_record(slot: i32) -> None
@extern("C")
def audit_expect(slot: i32, count: i32) -> None
@extern("C")
def audit_local(slot: i32) -> None
@extern("C")
def audit_parallel(group: i32, member: i32) -> None
@extern("C")
def audit_phase(group: i32) -> None
@extern("C")
def audit_argument(value: i32) -> i32
@extern("C")
def audit_scalars(a: i8, b: u64, flag: bool, glyph: u32, small: f32, large: f64) -> None
@extern("C")
def audit_release(slot: i32) -> None
@extern("C")
def audit_memory_zero() -> None
@extern("C")
def audit_memory_mark() -> None
@extern("C")
def audit_memory_same() -> None
@extern("C")
def audit_finish() -> None

def reader(incoming: i32, outgoing: i32, data: Buffer) -> None:
    for n in range(32):
        io.wait_readable(incoming)
        assert(read_byte(incoming) == i32(n))
        unsafe:
            audit_local(60)
        write_byte(outgoing, u8(data.read(0)))

def writer(incoming: i32, outgoing: i32) -> None:
    clock.sleep_ms(1)
    for n in range(32):
        io.yield_now()
        io.wait_writable(outgoing)
        write_byte(outgoing, u8(n))
        assert(read_byte(incoming) == 255)
        unsafe:
            audit_local(61)

def local_io() -> None:
    local: auto = Executor(mode="local")
    data: auto = Buffer(1)
    data.write(0, 255)
    unsafe:
        open_streams()
        a: auto = Task(reader, stream_fd(0), stream_fd(3), data, executor=local)
        b: auto = Task(writer, stream_fd(2), stream_fd(1), executor=local)
        a.join()
        b.join()
        close_streams()
    data.write(0, 0)

def record(slot: i32) -> i32:
    unsafe:
        audit_record(slot)
    return slot + 1

def local_job(slot: i32) -> None:
    unsafe:
        audit_local(slot)

struct Payload:
    data: Buffer
    text: str

struct Envelope:
    payload: Payload
    sequence: u32

def pair(group: i32, member: i32, item: Envelope, alias: Buffer) -> u32:
    unsafe:
        audit_parallel(group, member)
    assert(item.payload.data.read(0) == item.sequence)
    assert(alias.read(0) == item.sequence)
    assert(item.payload.text == "SHARED")
    return alias.read(0) + 1

def character() -> char:
    return '가'

def negative(value: f64) -> bool:
    return value < 0.0

def half(value: f64) -> f64:
    return value / 2.0

def argument(value: i32) -> i32:
    unsafe:
        return audit_argument(value)

def scalar_job(a: i8, b: u64, flag: bool, glyph: char, small: f32, large: f64) -> None:
    unsafe:
        audit_scalars(a, b, flag, u32(glyph), small, large)

def local_scopes(flag: bool) -> None:
    executor: auto = Executor(mode="local")
    if flag:
        first: auto = Task(local_job, 10, executor=executor)
        Task(local_job, argument(11), executor=executor)
        value: i32 = 51
        Task(record, value, executor=executor)
        value = 52
        unsafe:
            audit_expect(10, 0)
            audit_expect(11, 0)
    else:
        Task(local_job, 12, executor=executor)
    unsafe:
        if flag:
            audit_expect(10, 1)
            audit_expect(11, 1)
        else:
            audit_expect(12, 1)
    if flag:
        Task(local_job, 13, executor=executor)
        return
    Task(local_job, 14, executor=executor)

def conditional_join(flag: bool, slot: i32) -> None:
    executor: auto = Executor(mode="local")
    job: auto = Task(local_job, slot, executor=executor)
    if flag:
        job.join()
        unsafe:
            audit_expect(slot, 1)
    else:
        unsafe:
            audit_expect(slot, 0)

def first_byte(data: Buffer) -> u32:
    return data.read(0)

def local_results() -> None:
    executor: auto = Executor(mode="local")
    unsafe:
        audit_memory_mark()
    for i in range(4):
        job: auto = Task(first_byte, Buffer(1), executor=executor)
        result: auto = job.join()
        assert(result == 0)
        unsafe:
            audit_memory_same()
    discarded: auto = Task(record, 48, executor=executor)
    discarded.join()
    unsafe:
        audit_expect(48, 1)

def pool_runs(workers: i64) -> None:
    pool: auto = Executor(mode="pool", workers=workers)
    data: Buffer = Buffer(1)
    data.write(0, 27)
    item: auto = Envelope(Payload(data, "shared".upper()), 27)
    if True:
        first: auto = Task(pair, 0, 0, item, data, executor=pool)
        Task(pair, 0, 1, item, data, executor=pool)
        assert(data.read(0) == 27)
        assert(first.join() == 28)
    unsafe:
        audit_phase(0)
    if True:
        Task(pair, 1, 0, item, data, executor=pool)
        second: auto = Task(pair, 1, 1, item, data, executor=pool)
        data = Buffer(1)
        data.write(0, 9)
    unsafe:
        audit_phase(1)
    Task(scalar_job, -101, 18446744073709551615, True, '가', 1.25, -9.5, executor=pool)
    glyph: auto = Task(character, executor=pool)
    flag: auto = Task(negative, -2.5, executor=pool)
    number: auto = Task(half, -2.5, executor=pool)
    answer: f64 = number.join()
    assert(answer == -1.25)
    assert(flag.join())
    assert(glyph.join() == '가')

def thread_runs() -> None:
    executor: auto = Executor(mode="thread")
    data: Buffer = Buffer(1)
    item: auto = Envelope(Payload(data, "shared".upper()), 0)
    first: auto = Task(pair, 2, 0, item, data, executor=executor)
    second: auto = Task(pair, 2, 1, item, data, executor=executor)
    assert(second.join() == 1)
    assert(first.join() == 1)
    data.write(0, 5)
    unsafe:
        audit_phase(2)

def observe(data: Buffer, expected: u32, slot: i32) -> None:
    assert(data.read(0) == expected)
    record(slot)

def observe_text(text: str) -> None:
    assert(text == "TASK")
    record(42)

struct Buffers:
    first: Buffer
    second: Buffer

def capture_scopes() -> Buffer:
    executor: auto = Executor(mode="local")
    buffers: auto = Buffers(Buffer(1), Buffer(1))
    for i in range(6):
        buffers.first.write(0, u32(i))
        Task(observe, buffers.first, u32(i), 41, executor=executor)
        buffers.second.write(0, 8)
        if i < 3:
            continue
        break
    buffers.first.write(0, 77)
    Task(observe_text, "task".upper(), executor=executor)
    Task(observe, Buffer(1), 0, 43, executor=executor)
    if buffers.second.read(0) == 8:
        Task(observe, buffers.first, 77, 44, executor=executor)
        return buffers.first
    return buffers.second

def deferred_reads() -> None:
    data: Buffer = capture_scopes()
    executor: auto = Executor(mode="local")
    Task(observe, data, 77, 45, executor=executor)
    data = Buffer(1)
    data.write(0, 13)
    unsafe:
        audit_expect(45, 0)

def loops() -> None:
    outer: auto = Executor(mode="local")
    unsafe:
        audit_memory_mark()
    for i in range(128):
        unsafe:
            audit_memory_same()
        executor: auto = Executor(mode="local")
        Task(record, 20, executor=executor)
    for i in range(4):
        unsafe:
            audit_memory_same()
        Task(record, 21, executor=outer)
        continue
    for i in range(9):
        Task(record, 22, executor=outer)
        if i == 2:
            break
    count: i32 = 0
    while count < 3:
        Task(record, 23, executor=outer)
        count = count + 1
        if count == 1:
            continue
        break
    Task(record, 15, executor=outer)

def nested(slot: i32) -> None:
    executor: auto = Executor(mode="local")
    Task(record, slot, executor=executor)

def nested_runs() -> None:
    pool: auto = Executor(mode="pool", workers=2)
    Task(nested, 30, executor=pool)
    Task(nested, 31, executor=pool)

@resource(release_token)
struct Token:
    slot: i32

def release_token(token: Token) -> None:
    unsafe:
        audit_release(token.slot)

def resource_scope() -> None:
    pool: auto = Executor(mode="pool", workers=2)
    unsafe:
        token: Token = Token(40)
        Task(record, token.slot, executor=pool)

def unused_executor() -> None:
    executor: auto = Executor(mode="local")

def main() -> None:
    unsafe:
        audit_begin()
    local_io()
    local_scopes(True)
    local_scopes(False)
    conditional_join(True, 46)
    conditional_join(False, 47)
    local_results()
    pool_runs(2)
    thread_runs()
    deferred_reads()
    loops()
    nested_runs()
    resource_scope()
    unused_executor()
    unsafe:
        audit_finish()
    print("executor passed")
'''


with tempfile.TemporaryDirectory(prefix="executor space ", dir=work) as temporary:
    directory = Path(temporary)
    source, binary, ir, obj, audit, native = [directory / name for name in
        ("main.tp", "program", "main.ll", "main.o", "audit.c", "audit.o")]
    source.write_text(PROGRAM)
    audit.write_text(AUDIT)
    report = run(compiler, source, "--explain-memory").stdout
    assert b"-> pair argument 2 (Envelope) retained until join; shared read of Buffer.0.0" in report
    assert b"-> observe_text argument 0 (str) retained until join" in report
    assert b"guarded join before release:" in report
    assert b"explicit join of Task" in report and b"-> u32; releases this Task's captures" in report
    run(clang, "-std=c11", "-pthread", "-c", audit, "-o", native)

    def check(asan=False):
        result = run(binary, timeout=30)
        # LLVM's ASan prints this advisory even with the fiber switch hooks.
        warning = rb"==\d+==WARNING: ASan doesn't fully support makecontext/swapcontext functions and may produce false positives in some cases!\n"
        assert result.stdout == b"executor passed\n", result
        assert not result.stderr or (asan and re.fullmatch(warning, result.stderr)), result

    for lto in ("off", "thin"):
        run(compiler, source, "--lto", lto, "--link-object", native, "-l", "pthread", "-o", binary)
        check()

    runtime_sources = sorted((root / "runtime/src").glob("*.c"))
    audited = [audit, *runtime_sources, "-DTAIPAN_AUDIT_ALLOCATIONS", "-pthread",
               "-I" + str(root / "runtime/include"), "-I" + str(root / "frontend/include"),
               "-Wl,--wrap=malloc", "-Wl,--wrap=calloc", "-Wl,--wrap=free",
               "-Wl,--wrap=pthread_create", "-licuuc", "-licudata", "-lm"]
    for mode, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, source, mode, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, *audited, "-o", binary)
            check()
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        ir, *audited, "-o", binary)
    check(asan=True)

    if os.environ.get("TAIPAN_TEST_TSAN") == "1":
        # Clang needs the function attribute to instrument pre-existing IR.
        # Leave malloc and pthread hooks to TSan for this separate run.
        original = ir.read_text()
        instrumented, count = re.subn(r"^(define .*\)) \{$", r"\1 sanitize_thread {", original, flags=re.M)
        assert count > 0 and count == len(re.findall(r"^define ", original, flags=re.M))
        checked = directory / "checked.ll"
        checked.write_text(instrumented)
        run(clang, "-O1", "-g", "-fsanitize=thread", "-fno-omit-frame-pointer",
            checked, audit, *runtime_sources, "-pthread",
            "-I" + str(root / "runtime/include"), "-I" + str(root / "frontend/include"),
            "-licuuc", "-licudata", "-lm", "-o", binary)
        check()

    # The checked-in example exercises native linking with no additional flags.
    run(compiler, root / "examples/tasks.tp", "-o", binary)
    result = run(binary)
    assert result.stdout.splitlines() == [b"100", b"400"], result

    # All import spellings must reach the same compiler-known operations.
    for statement, submit, create in (
        ("import std.concurrent", "std.concurrent.Task", "std.concurrent.Executor"),
        ("import std.concurrent as jobs", "jobs.Task", "jobs.Executor"),
        ("from std.concurrent import Task as Start, Executor as Pool", "Start", "Pool"),
    ):
        source.write_text(f'''{statement}
def value() -> i64:
    return 42
def main() -> None:
    local: auto = {create}(mode="local")
    job: auto = {submit}(value, executor=local)
    print(job.join())
''')
        run(compiler, source, "-o", binary)
        assert run(binary).stdout == b"42\n", statement

    # Guarded cleanup is still emitted after explicit joins. It must not
    # generate a warning if every path already consumed the handle.
    source.write_text(CONCURRENT + '''def echo(value: i64) -> i64:
    return value

def main() -> None:
    local: auto = Executor(mode="local")
    for i in range(2):
        job: auto = Task(echo, i, executor=local)
        if i == 0:
            print(job.join())
            continue
        print(job.join())
''')
    assert not run(compiler, source, "--check").stderr
    assert not run(compiler, source, "-o", binary).stderr
    assert run(binary).stdout == b"0\n1\n"

    # Propagating Err leaves before the explicit join. The local job must
    # still see its managed capture before the caller observes the error.
    source.write_text('''from std.concurrent import Task, Executor

def mark(text: str) -> None:
    print(text)

def source(n: i64) -> Result[i64, str]:
    print(n)
    if n < 0:
        return Result.Err("failed".upper())
    return Result.Ok(n)

def forward[T, E](value: Result[T, E]) -> Result[T, E]:
    return Result.Ok(try value)

def check(n: i64) -> Result[bool, str]:
    local: auto = Executor(mode="local")
    msg: auto = "child".upper()
    job: auto = Task(mark, msg, executor=local)
    v: auto = try forward(source(n))
    job.join()
    return Result.Ok(v > 0)

def main() -> None:
    for n in [-1, 1]:
        match check(n):
            case Result.Ok(ok):
                print(ok)
            case Result.Err(reason):
                print(reason)
''')
    diagnostic = run(compiler, source, "-o", binary).stderr
    assert diagnostic.count(b"automatically joined") == 1, diagnostic
    assert run(binary).stdout == b"-1\nCHILD\nFAILED\n1\nCHILD\nTrue\n"

    # One warning per submission site, even across multiple exits and
    # repeated calls. Attribute the partial join to the imported source.
    (directory / "jobs.tp").write_text(CONCURRENT + '''def emit(value: i64) -> None:
    print(value)

def submit(flag: bool) -> None:
    local: auto = Executor(mode="local")
    job: auto = Task(emit, 7, executor=local)
    if flag:
        job.join()
''')
    source.write_text(CONCURRENT + '''import jobs

def main() -> None:
    jobs.submit(True)
    jobs.submit(False)
    local: auto = Executor(mode="local")
    for i in range(3):
        Task(jobs.emit, i, executor=local)
        if i == 0:
            continue
        break
''')
    for flags in (("--check",), ("-o", binary)):
        diagnostic = run(compiler, source, *flags).stderr
        warnings = [line for line in diagnostic.splitlines() if b"warning: " in line]
        assert len(warnings) == 2 and all(b"automatically joined" in line for line in warnings), diagnostic
        assert any(b"jobs.tp:8:" in line for line in warnings), diagnostic
        assert any(b"main.tp:10:" in line for line in warnings), diagnostic
    assert run(binary).stdout == b"7\n7\n0\n1\n"

    # Dynamic capacity errors belong to runtime; compile-time constants are
    # rejected by the frontend. No attempt is made to create an unbounded pool.
    source.write_text(CONCURRENT + 'def create(count: i64) -> None:\n'
                      '    pool: auto = Executor(mode="pool", workers=count)\n'
                      'def main() -> None:\n    create(0)\n')
    run(compiler, source, "-o", binary)
    run(binary, failure=True, contains="worker")

    prefix = CONCURRENT + 'def job(value: i64) -> None:\n    print(value)\n\ndef main() -> None:\n'
    rejections = [
        '    pool: auto = Executor(mode="pool")\n',
        '    pool: auto = Executor(mode="missing")\n',
        '    pool: auto = Executor(mode="pool", workers=0)\n',
        '    pool: auto = Executor(mode="local", workers=1)\n',
        '    pool: auto = Executor(mode="local")\n    other: auto = pool\n',
        '    pool: auto = Executor(mode="local")\n    pool = Executor(mode="local")\n',
        '    pool: auto = Executor(mode="local")\n    first: auto = Task(job, 1, executor=pool)\n    alias: auto = first\n',
        '    pool: auto = Executor(mode="local")\n    first: auto = Task(job, 1, executor=pool)\n    first = Task(job, 2, executor=pool)\n',
        '    Task(job, 1, executor=Executor(mode="local"))\n',
        '    pool: auto = Executor(mode="local")\n    first: auto = Task(job, 1, executor=pool)\n    print(first)\n',
    ]
    for index, body in enumerate(rejections):
        source.write_text(prefix + body)
        result = run(compiler, source, "--check", failure=True)
        assert b"internal compiler error" not in result.stderr, (index, result.stderr)
    source.write_text(CONCURRENT + 'def capture(value: i64) -> Buffer:\n    return Buffer(value)\n'
                      'def main() -> None:\n    pool: auto = Executor(mode="local")\n'
                      '    Task(capture, 1, executor=pool)\n')
    result = run(compiler, source, "--check", failure=True)
    assert b"internal compiler error" not in result.stderr, result.stderr

    conflicts = CONCURRENT + '''struct Wrapper:
    data: Buffer

def observe(data: Buffer) -> u32:
    return data.read(0)

def write(data: Buffer) -> None:
    data.write(0, 7)

def forward(data: Buffer) -> None:
    write(data)

def identity(data: Buffer) -> Buffer:
    return data

def indirect_writer(data: Buffer) -> None:
    alias: auto = identity(data)
    alias.write(0, 7)

def overlapping(readable: Buffer, writable: Buffer) -> None:
    executor: auto = Executor(mode="thread")
    Task(observe, readable, executor=executor)
    write(writable)

def main() -> None:
    pool: auto = Executor(mode="pool", workers=2)
    data: Buffer = Buffer(1)
'''
    # This control distinguishes valid calls with two distinct buffers from
    # the very same callee receiving aliases in the final rejection below.
    source.write_text(conflicts + '    overlapping(data, Buffer(1))\n')
    run(compiler, source, "--check")
    shared = '    Task(observe, data, executor=pool)\n'
    source.write_text(conflicts + shared + '    data.write(0, 1)\n')
    run(compiler, source, "--check", failure=True, contains="live Task capture")
    source.write_text(conflicts + '    Task(indirect_writer, data, executor=pool)\n')
    run(compiler, source, "--check", failure=True, contains="Task target may mutate a captured resource")
    named = '    job: auto = Task(observe, data, executor=pool)\n'
    condition = '    if data.length() > 0:\n        job.join()\n'
    # A write after a branch is safe only if all paths have ended this borrow.
    source.write_text(conflicts + named + condition + '    else:\n        job.join()\n    write(data)\n')
    run(compiler, source, "--check")
    for body in (
        condition + '    write(data)\n',
        '    sibling: auto = Task(observe, data, executor=pool)\n    job.join()\n    write(data)\n',
    ):
        source.write_text(conflicts + named + body)
        run(compiler, source, "--check", failure=True, contains="live Task capture")
    for body in (
        '    job.join()\n    job.join()\n',
        condition + '    job.join()\n',
        '    for i in range(2):\n        job.join()\n',
        '    job.join(1)\n',
    ):
        source.write_text(conflicts + named + body)
        result = run(compiler, source, "--check", failure=True)
        assert result.returncode > 0 and b"internal compiler error" not in result.stderr, (body, result.stderr)
        assert b"join" in result.stderr.lower(), (body, result.stderr)
    for body in (
        shared + '    if data.length() > 0:\n        forward(data)\n',
        shared + '    for i in range(2):\n        write(data)\n',
        shared + '    if True:\n        Task(observe, data, executor=pool)\n    write(data)\n',
        shared + '    alias: Buffer = identity(data)\n    write(alias)\n',
        shared + '    Task(forward, data, executor=pool)\n',
        '    box: auto = Wrapper(data)\n    Task(observe, box.data, executor=pool)\n    write(data)\n',
        '    overlapping(data, data)\n',
    ):
        source.write_text(conflicts + body)
        result = run(compiler, source, "--check", failure=True)
        assert result.returncode > 0 and b"internal compiler error" not in result.stderr, (body, result.stderr)
        assert any(reason in result.stderr for reason in (b"Task", b"mutation", b"overlap")), (body, result.stderr)
    source.write_text(CONCURRENT + '@no_alloc\ndef pure() -> None:\n'
                      '    pool: auto = Executor(mode="local")\n')
    run(compiler, source, "--check", failure=True, contains="@no_alloc function may allocate")
    source.write_text(CONCURRENT + 'def capture(value: i32*) -> None:\n    return\n'
                      'def main() -> None:\n    pool: auto = Executor(mode="local")\n'
                      '    value: i32 = 0\n    unsafe:\n'
                      '        Task(capture, &value, executor=pool)\n')
    result = run(compiler, source, "--check", failure=True)
    assert b"internal compiler error" not in result.stderr, result.stderr
    source.write_text(CONCURRENT + '@extern("C")\ndef external(value: i64) -> None\n'
                      'def main() -> None:\n    pool: auto = Executor(mode="local")\n'
                      '    unsafe:\n        Task(external, 1, executor=pool)\n')
    result = run(compiler, source, "--check", failure=True)
    assert b"internal compiler error" not in result.stderr, result.stderr

    # Both zero-delay yield and timed suspension must run the other ready
    # callback before resuming. This also exercises mixed std namespaces.
    source.write_text('''import std.concurrent, std.timer
from std.concurrent import Task, Executor

def pause(delay: i64) -> None:
    print(1)
    std.timer.sleep_ms(delay)
    print(3)

def mark() -> None:
    print(2)

def main() -> None:
    local: auto = Executor(mode="local")
    for delay in range(2):
        first: auto = Task(pause, delay, executor=local)
        second: auto = Task(mark, executor=local)
        first.join()
        second.join()
''')
    for lto in ("off", "thin"):
        run(compiler, source, "--lto", lto, "-o", binary)
        assert run(binary).stdout == b"1\n2\n3\n" * 2

    # A timer on its own must not pull in the hosted executor or its stacks.
    source.write_text('''from std.timer import sleep_ms as wait
def main() -> None:
    wait(0)
    wait(1)
''')
    for lto in ("off", "thin"):
        run(compiler, source, "--lto", lto, "-o", binary)
        run(binary)
        symbols = run("nm", binary).stdout
        assert b"__taipan_sleep_ms" in symbols and b"clock_nanosleep" in symbols, symbols
        for unused in (b"__taipan_task_", b"__taipan_executor_", b"swapcontext", b"pthread_create"):
            assert unused not in symbols, symbols

    for delay, message in ((-1, "negative sleep_ms duration"), (9223372036854775807, "duration is too large")):
        source.write_text(f'''from std.timer import sleep_ms
def pause(delay: i64) -> None:
    sleep_ms(delay)

def main() -> None:
    pause({delay})
''')
        run(compiler, source, "-o", binary)
        run(binary, failure=True, contains=message, timeout=5)

    # Importing the modules alone must not link their hosted providers.
    source.write_text(CONCURRENT + 'import std.timer\ndef main() -> None:\n    return\n')
    run(compiler, source, "-o", binary)
    symbols = run("nm", binary).stdout
    assert b"__taipan_task_" not in symbols and b"__taipan_executor_" not in symbols, symbols
    assert b"__taipan_sleep_ms" not in symbols, symbols
    dependencies = run("readelf", "-d", binary).stdout
    assert b"libpthread" not in dependencies and b"libicu" not in dependencies, dependencies

print("std.concurrent ELF/ThinLTO, LLVM/object O0/O3, real threads, explicit and scoped joins, allocation audit and ASan/UBSan passed")
