"""Incremental native codegen, invalidation and Hiss integration."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile

cc, hiss, work = (Path(p).resolve() for p in sys.argv[1:])


def run(*args, failure=False):
    r = subprocess.run(args, capture_output=True, timeout=60)
    assert (r.returncode != 0) == failure, (args, r.returncode, r.stderr)
    return r


def report(r):
    rows = [json.loads(line.removeprefix("taipanc timings: "))
            for line in r.stderr.decode().splitlines() if line.startswith("taipanc timings: ")]
    assert len(rows) == 1 and rows[0]["cache_write_errors"] == 0, r.stderr
    return rows[0]


with tempfile.TemporaryDirectory(prefix="incremental space ", dir=work) as tmp:
    root = Path(tmp)
    cache = root / "cache"
    os.environ["XDG_CACHE_HOME"] = str(cache)
    main, lib, program = root / "main.tp", root / "numbers.tp", root / "app"
    main.write_text("""import numbers

def label() -> str:
    return "hello"

def main() -> None:
    print(label())
    print(numbers.answer())
    print(numbers.other())
""")
    source = """def answer() -> i32:
    return 16

def other() -> i32:
    return 80
"""
    lib.write_text(source)

    def build(expected, modules, functions, *args):
        stats = report(run(cc, main, "--time-report", *args, "-o", program))
        assert stats["incremental"] == "active", stats
        assert (stats["module_hits"], stats["module_misses"]) == modules, stats
        assert (stats["function_hits"], stats["function_misses"]) == functions, stats
        run(cc, main, "--no-incremental", "-o", root / "full")
        assert run(program).stdout == run(root / "full").stdout == expected, stats

    original = b"hello\n16\n80\n"
    build(original, (0, 2), (0, 4))
    build(original, (2, 0), (4, 0), "--threads", "1")
    # Change the implementation but keep its ABI. Only one object is stale.
    lib.write_text(source.replace("16", "17"))
    edited = b"hello\n17\n80\n"
    build(edited, (1, 1), (3, 1))
    # Changing the ABI also invalidates main's call site.
    lib.write_text(source.replace("16", "17").replace("i32", "i64", 1))
    build(edited, (0, 2), (2, 2))
    # A private constant must be part of its owner's key.
    main.write_text(main.read_text().replace("hello", "world"))
    build(b"world\n17\n80\n", (1, 1), (3, 1))

    # Changing a module must never bypass libmemprove or publish a stale ELF.
    previous = program.read_bytes()
    lib.write_text(lib.read_text() + """
def invalid() -> Slice[i32]:
    values: Array[i32, 1] = [1]
    return values[:]
""")
    assert b"numbers.tp" in run(cc, main, "-o", program, failure=True).stderr
    assert program.read_bytes() == previous
    lib.write_text(source)
    main.write_text(main.read_text().replace("world", "hello"))
    build(original, (2, 0), (4, 0))

    # Corrupt every object, leaving the module manifests in place. A partial
    # module read must never append duplicate objects to the link.
    entries = [p for p in (cache / "taipanc").rglob("*") if p.is_file()]
    objects = [p for p in entries if p.read_bytes()[64:68] == b"\x7fELF"]
    assert len(objects) >= 4
    for path in objects:
        path.write_bytes(b"truncated")
    build(original, (0, 2), (0, 4))
    build(original, (2, 0), (4, 0))
    for path in set(entries) - set(objects):
        path.write_bytes(b"invalid manifest")
    build(original, (0, 2), (4, 0))

    os.environ["XDG_CACHE_HOME"] = str(root / "parallel")
    def compile_copy(index):
        target = root / f"copy{index}"
        run(cc, main, "--incremental", "-o", target)
        assert run(target).stdout == original

    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(compile_copy, range(8)))
    build(original, (2, 0), (4, 0))

    # Hiss can skip the entire compiler, or ask it to bypass its object cache.
    args = [hiss, "build", main, "--compiler", cc, "--time-report", "-o", program]
    assert report(run(*args))["module_hits"] == 2
    assert b"FRESH " in run(*args).stderr
    lib.write_text(source.replace("16", "17"))
    assert report(run(*args))["function_misses"] == 1
    assert run(program).stdout == edited
    assert report(run(*args, "--rebuild"))["incremental"] == "disabled"

    stats = report(run(cc, main, "--incremental", "--time-report", "--lto", "thin", "-o", program))
    assert stats["incremental"] == "thin-lto" and run(program).stdout == edited
    obj = root / "main.o"
    run(cc, main, "--emit-object", "-o", obj)
    assert obj.read_bytes().startswith(b"\x7fELF")

    # A non-directory cache root must leave compilation usable.
    os.environ["XDG_CACHE_HOME"] = str(obj)
    assert report(run(cc, main, "--time-report", "-o", program))["incremental"] == "unavailable"
    assert run(program).stdout == edited
