"""Exercise the compiler-private executor and a libc-free host ELF harness."""
from pathlib import Path
import os
import platform
import subprocess
import sys
import tempfile

clang, root, work = [Path(value).resolve() for value in sys.argv[1:]]


def run(*args):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert result.returncode == 0, (args, result.returncode, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="task core ", dir=work) as temporary:
    directory = Path(temporary)
    core = root / "runtime/src/task.c"
    include = root / "runtime/include"
    fixture = root / "tests/task-runtime.c"
    binary = directory / "task-test"
    for options in (("-O0",), ("-O2",), ("-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer")):
        run(clang, "-std=c11", "-Wall", "-Wextra", "-Werror", *options,
            "-I", include, fixture, core, "-pthread", "-o", binary)
        assert b"concurrent workers passed" in run(binary).stdout

    # The object has no allocator, libc, atomics helper or OS imports.
    obj = directory / "task.o"
    run(clang, "-std=c11", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
        "-I", include, "-c", core, "-o", obj)
    assert not run("nm", "-u", obj).stdout.strip()

    # Execute core scheduling in a host-only startup harness. This demonstrates
    # the dependency boundary, not validation on an MCU/RTOS or its interrupts.
    if platform.system() == "Linux" and platform.machine() == "x86_64":
        probe = directory / "probe.c"
        probe.write_text('''#include "taipan/task.h"
static enum taipan_task_poll_result poll(struct taipan_task *task, void *data) {
    unsigned *count = data;
    ++*count;
    if (*count == 3) return TAIPAN_TASK_COMPLETE;
    __taipan_task_wake(task);
    return TAIPAN_TASK_PENDING;
}
int probe(void) {
    struct taipan_executor executor;
    struct taipan_task task;
    unsigned count = 0;
    if (!__taipan_executor_init(&executor, 0, 0, 0, 0)) return 1;
    if (!__taipan_task_init(&task, &executor, poll, &count)) return 2;
    if (!__taipan_task_submit(&task)) return 3;
    while (__taipan_executor_poll_one(&executor)) {}
    return count != 3 || !__taipan_task_done(&task);
}
''')
        entry = directory / "entry.S"
        entry.write_text('.text\n.globl _start\n_start:\n  call probe\n  mov %eax, %edi\n'
                         '  mov $60, %eax\n  syscall\n.section .note.GNU-stack,"",@progbits\n')
        run(clang, "-std=c11", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-nostdlib", "-static", "-no-pie", "-I", include, entry, probe, obj, "-o", binary)
        run(binary)
        assert b"(NEEDED)" not in run("readelf", "-d", binary).stdout

print("Task core O0/O2, ASan/UBSan, platform-thread tests and libc-free host ELF passed")
