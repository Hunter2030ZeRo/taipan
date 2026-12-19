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

    # Observe each stage independently of the final object cache.
    os.environ["XDG_CACHE_HOME"] = str(root / "stages")
    main.write_text("""import numbers

def twice(a: i32) -> i32:
    return numbers.answer(a) * 2

def main() -> None:
    print(twice(7))
    print(numbers.other(5))
""")
    library = """def answer(a: i32) -> i32:
    return a + 1

def other(a: i32) -> i32:
    x: i32 = a
    while x > 2:
        x = x - 1
    return x
"""
    lib.write_text(library)
    fields = ("parse_hits", "parse_misses", "semantic_hits", "tir_hits", "local_proof_hits", "llvm_ir_hits")

    def stages(expected, *args):
        stats = report(run(cc, main, "--time-report", *args, "-o", program))
        run(cc, main, "--no-incremental", "-o", root / "full")
        assert run(program).stdout == run(root / "full").stdout == expected, stats
        return tuple(stats[k] for k in fields)

    assert stages(b"16\n2\n") == (0, 2, 0, 0, 0, 0)
    assert stages(b"16\n2\n") == (2, 0, 3, 3, 4, 3)
    assert stages(b"16\n2\n", "--no-incremental") == (0,) * 6
    assert stages(b"16\n2\n", "--lto", "thin") == (0,) * 6
    # Recover missing bitcode even when the whole native module is still cached.
    bitcode = [p for p in (root / "stages").rglob("*") if p.is_file() and p.read_bytes()[64:68] == b"BC\xc0\xde"]
    assert len(bitcode) == 3
    for path in bitcode:
        path.write_bytes(b"broken")
    assert stages(b"16\n2\n") == (2, 0, 3, 3, 4, 0)
    assert stages(b"16\n2\n") == (2, 0, 3, 3, 4, 3)

    # A leaf edit preserves its caller and the other function in the edited module.
    lib.write_text(library.replace("a + 1", "a + 2"))
    assert stages(b"18\n2\n") == (1, 1, 2, 2, 3, 2)
    # Move the second function and shift both AST indices and symbol numbers.
    lib.write_text(library.replace("return a + 1", "t: i32 = a + 3\n    return t"))
    assert stages(b"20\n2\n")[0:4] == (1, 1, 2, 2)
    # Changing a direct callee's return type must invalidate its caller.
    lib.write_text(library.replace("a: i32) -> i32", "a: i64) -> i64", 1))
    previous = program.read_bytes()
    for flag in ("--incremental", "--no-incremental"):
        error = run(cc, main, flag, "-o", program, failure=True)
        assert b"main.tp" in error.stderr and program.read_bytes() == previous
        if flag == "--incremental":
            incremental_error = error.stderr
        else:
            assert error.stderr == incremental_error

    # A changed callee can change the whole-program allocation fixed point
    # without changing its signature or the cached caller body.
    main.write_text(main.read_text().replace("def twice", "@no_alloc\ndef twice"))
    lib.write_text(library)
    stages(b"16\n2\n")
    lib.write_text(library.replace("return a + 1", "data: Buffer = Buffer(3)\n    return a + 1"))
    for flag in ("--incremental", "--no-incremental"):
        assert b"@no_alloc" in run(cc, main, flag, "-o", program, failure=True).stderr
    assert run(program).stdout == b"16\n2\n"


    # A replayed function moves after an earlier edit. Its runtime error
    # must use the new source offset, even if its own syntax is identical.
    overflow = """def before() -> i32:
    return 1

def plus(x: i32) -> i32:
    return x + 1

def main() -> None:
    print(plus(2147483647))
"""
    errors = []
    for replacement in ("return 1", "y: i32 = 1\n    return y"):
        main.write_text(overflow.replace("return 1", replacement))
        stats = report(run(cc, main, "--incremental", "--time-report", "-o", program))
        if errors:
            assert stats["tir_hits"] == 1, stats
        errors.append(run(program, failure=True).stderr)
        run(cc, main, "--no-incremental", "-o", program)
        assert errors[-1] == run(program, failure=True).stderr and b"overflow" in errors[-1]
    assert errors[0] != errors[1]

    # Ownership analysis includes transitive calls, callbacks and releasers.
    os.environ["XDG_CACHE_HOME"] = str(root / "ownership")
    def ownership(source, expected, hits, misses, *args):
        main.write_text(source)
        result = run(cc, main, "--time-report", *args, "-o", program)
        stats = report(result)
        assert (stats["ownership_hits"], stats["ownership_misses"]) == (hits, misses), stats
        full = run(cc, main, "--no-incremental", "-o", root / "full")
        assert run(program).stdout == run(root / "full").stdout == expected, stats
        assert full.stderr == result.stderr.split(b"taipanc timings: ")[0], result.stderr
        return stats, full.stderr

    def rejected(source, message):
        previous = program.read_bytes()
        main.write_text(source)
        cached = run(cc, main, "--incremental", "-o", program, failure=True)
        full = run(cc, main, "--no-incremental", "-o", program, failure=True)
        assert message in cached.stderr and cached.stderr == full.stderr, cached.stderr
        assert program.read_bytes() == previous

    chain = """from std.concurrent import Executor, Task

struct Packet:
    data: Buffer

def fetch(item: Packet) -> Buffer:
    return item.data

def forward(item: Packet) -> Buffer:
    return fetch(item)

def inspect(item: Packet) -> u32:
    return forward(item).read(0)

def separate() -> i32:
    values: auto = Vec[i32]()
    values.append(5)
    return values.pop()

def main() -> None:
    data: auto = Buffer(2)
    data.write(0, 7)
    item: auto = Packet(data)
    pool: auto = Executor(mode="local")
    job: auto = Task(inspect, item, executor=pool)
    print(job.join())
    print(separate())
"""
    ownership(chain, b"7\n5\n", 0, 5)
    warm, _ = ownership(chain, b"7\n5\n", 5, 0)
    assert warm["managed_proof_hits"] == warm["buffer_lifetime_hits"] == 5, warm
    assert warm["execution_hits"] == 1, warm
    ownership(chain, b"7\n5\n", 0, 0, "--no-incremental")
    ownership(chain, b"7\n5\n", 0, 0, "--lto", "thin")

    # Inserting an independent function shifts function IDs. Only it is new.
    added = "def unrelated() -> Buffer:\n    return Buffer(9)\n\n"
    ownership(chain.replace("def fetch", added + "def fetch"), b"7\n5\n", 5, 1)
    # Borrowed -> fresh changes the leaf, both wrappers and the Task owner.
    # The independent Vec function survives, including its renumbered type.
    ownership(chain.replace("return item.data", "return Buffer(1)"), b"0\n5\n", 1, 4)
    ownership(chain.replace("append(5)", "append(10)"), b"7\n10\n", 3, 2)
    rejected(chain.replace("return item.data", "item.data.write(0, 9)\n    return item.data"),
             b"mutable capture")
    automatic = chain.replace("print(job.join())", "print(42)")
    _, before = ownership(automatic, b"42\n5\n", 4, 1)
    moved, after = ownership("\n\n" + automatic, b"42\n5\n", 5, 0)
    assert moved["execution_hits"] == 1 and before != after and b"automatically joined" in after

    # No stale result when an unchanged caller writes through a returned alias.
    alias = """struct Pair:
    a: Buffer
    b: Buffer

def pick(p: Pair) -> Buffer:
    return p.a

def relay(p: Pair) -> Buffer:
    return pick(p)

def main() -> None:
    p: auto = Pair(Buffer(2), Buffer(3))
    saved: auto = relay(p)
    p.b.write(0, 1)
    print(saved.length())
"""
    ownership(alias, b"2\n", 0, 3)
    ownership(alias, b"2\n", 3, 0)
    rejected(alias.replace("return p.a", "return p.b"), b"mutation conflicts")

    # The recursive component and its callers must invalidate together.
    recursive = """struct Packet:
    data: Buffer

def left(item: Packet, n: i32) -> Buffer:
    if n == 0:
        return item.data
    return right(item, n - 1)

def right(item: Packet, n: i32) -> Buffer:
    if n == 0:
        return item.data
    return left(item, n - 1)

def main() -> None:
    print(left(Packet(Buffer(2)), 3).length())
"""
    ownership(recursive, b"2\n", 0, 3)
    ownership(recursive, b"2\n", 3, 0)
    changed = recursive.replace("return item.data", "return Buffer(3)", 1)
    ownership(changed, b"2\n", 0, 3)
    ownership(changed, b"2\n", 3, 0)

    resource = """@resource(release)
struct Token:
    tag: i32

def release(value: Token) -> None:
    print(42)

def make() -> Token:
    unsafe:
        return Token(12)

def main() -> None:
    t: auto = make()
    print(1)
"""
    ownership(resource, b"1\n42\n", 0, 3)
    ownership(resource, b"1\n42\n", 3, 0)
    ownership(resource.replace("print(42)", "print(43)"), b"1\n43\n", 0, 3)
    # Changing the handle layout leaves its nominal ID and syntax of uses intact.
    ownership(resource.replace("tag: i32", "tag: i64"), b"1\n42\n", 0, 3)

    # A torn snapshot is a miss. Repopulation also restores join diagnostics.
    for path in (root / "ownership" / "taipanc").rglob("*"):
        if path.is_file():
            path.write_bytes(b"truncated")
    ownership(automatic, b"42\n5\n", 0, 5)
    ownership(automatic, b"42\n5\n", 5, 0)
