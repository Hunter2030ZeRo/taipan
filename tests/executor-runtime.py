"""Exercise hosted executor scheduling, scoped joins and explicit storage cleanup."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

clang, root, work = [Path(value).resolve() for value in sys.argv[1:]]
work.mkdir(parents=True, exist_ok=True)


def run(*args, expected=0):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert result.returncode == expected, (args, result.returncode, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="hosted executor ", dir=work) as temporary:
    binary = Path(temporary) / "executor-test"
    for options in (("-O0",), ("-O2",), ("-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer")):
        run(clang, "-std=c11", "-Wall", "-Wextra", "-Werror", *options,
            "-I", root / "runtime/include", root / "tests/executor-runtime.c",
            root / "runtime/src/executor.c", root / "runtime/src/task.c",
            root / "runtime/src/timer.c", "-pthread",
            "-Wl,--wrap=calloc,--wrap=free,--wrap=pthread_create", "-o", binary)
        assert b"allocation cleanup passed" in run(binary).stdout
        for case in ("mode", "zero", "negative", "workers", "huge", "allocation", "threads",
                     "task-allocation", "task-thread", "unjoined", "owner", "blocking", "closed", "invalid", "delay"):
            result = run(binary, case, expected=1)
            assert b"Taipan runtime error" in result.stderr, (case, result.stderr)
            assert b"AddressSanitizer" not in result.stderr and b"runtime error:" not in result.stderr.replace(b"Taipan runtime error", b"")
            if case in ("blocking", "closed", "invalid", "delay"):
                assert b"at byte 88:" in result.stderr, (case, result.stderr)

print("Hosted executor O0/O2, ASan/UBSan, real threads, bounded workers and failure diagnostics passed")
