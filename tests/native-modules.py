"""Exercise source modules, imported C/C++ headers and Hiss dependency handling."""
from pathlib import Path
import json
import resource
import subprocess
import sys
import tempfile

compiler, tools, hiss, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="module space ", dir=work) as temporary:
    project = Path(temporary) / "project"
    extra = Path(temporary) / "extra"
    project.mkdir()
    extra.mkdir()
    def write(name, text):
        path = project / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return path
    common = write("common.tp", '''proto Value:
    def value(self) -> i32

@follows(Value)
struct Point:
    x: i32
    def value(self) -> i32:
        return self.x
    def set(self, value: i32) -> None:
        self.x = value

struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value

enum Result[T]:
    Some(value: T)
    Empty

def identity[T](value: T) -> T:
    return value

def describe[T: Value](value: T) -> i32:
    return value.value()

@no_alloc
def tail[T](value: Slice[T]) -> Slice[T]:
    return value[1:]

def label() -> str:
    return "one"

def change(value: Buffer) -> None:
    value.write(0, 7)

@test
def library_case() -> None:
    assert(identity(1) == 1)
''')
    write("pkg/left.tp", '''from common import Point, identity
import c "native.h" as c

@extern("C")
def abs(value: i32) -> i32

def helper() -> i32:
    return 1

def make() -> Point:
    unsafe:
        assert(abs(-2) == 2)
        return Point(identity(c.magic()) + helper() - 1)
''')
    left_header = write("pkg/native.h", '#define OFFSET 3\nstatic inline int magic(void) { return 31; }\n')
    write("other/right.tp", '''from common import Point
import cpp "native.hpp" as c

@extern("C")
def abs(value: i32) -> i32

def helper() -> i32:
    return 2

def make() -> Point:
    unsafe:
        assert(abs(-3) == 3)
        return Point(c.tools.magic() + helper() - 2)
''')
    write("other/native.hpp", 'namespace tools { inline int magic() { return 37; } }\n')
    write("native.h", 'static inline int magic(void) { return 99; }\n')
    shared = extra / "shared.tp"
    shared.write_text("def answer() -> i32:\n    return 7\n")
    (project / "common_alias.tp").symlink_to(common)
    main = write("main.tp", '''import pkg.left
import other.right as right
import common_alias as alias
import shared
from common import Point, Box, Result, describe, tail, label, change
from pkg.left import Point as ReexportedPoint
import c "native.h" as c

@test
def root_case() -> None:
    assert(describe(Point(3)) == 3)

def main() -> None:
    first: ReexportedPoint = pkg.left.make()
    second: alias.Point = right.make()
    saved: auto = first
    first.set(10)
    assert(saved.x > 0)
    assert(first.x == 10)
    boxed: Box[Point] = Box(second)
    assert(boxed.get().value() > 0)
    result: Result[i32] = Result.Some(describe(first))
    match result:
        case Result.Some(value):
            assert(value == 10)
        case Result.Empty:
            assert(False)
    values: Array[i32, 3] = [1, 2, 3]
    view: auto = tail(values[:])
    values[1] = 9
    assert(view[0] == 2)
    buffer: auto = Buffer(1)
    change(buffer)
    assert(buffer.read(0) == 7)
    assert(pkg.left.c.OFFSET == 3)
    assert(shared.answer() == 7)
    unsafe:
        assert(c.magic() == 99)
    print(label())
    print(saved.x)
    print(second.x)
''')
    arguments = ["--module-path", extra]
    binary = Path(temporary) / "program"
    run(compiler, main, "--check", failure=True, contains="cannot find module 'shared'")
    run(compiler, main, "--check", *arguments)
    metadata = json.loads(run(compiler, main, "--build-inputs", *arguments).stdout)
    expected_modules = {main.resolve(), common.resolve(), (project / "pkg/left.tp").resolve(), (project / "other/right.tp").resolve(), shared.resolve()}
    assert set(map(Path, metadata["modules"])) == expected_modules
    assert metadata["entrypoint"] and expected_modules <= set(map(Path, metadata["files"]))
    assert left_header.resolve() in set(map(Path, metadata["files"]))
    assert not json.loads(run(compiler, common, "--build-inputs").stdout)["entrypoint"]
    expected = "one\n31\n37\n"
    run(compiler, main, "-o", binary, *arguments)
    assert run(binary).stdout == expected
    for mode, suffix in (("--emit-llvm", ".ll"), ("--emit-object", ".o")):
        artifact = Path(temporary) / ("module" + suffix)
        run(compiler, main, mode, "-o", artifact, *arguments)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, runtime, "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
            assert run(binary).stdout == expected
    ir = Path(temporary) / "module.ll"
    run(compiler, main, "--emit-llvm", "-o", ir, *arguments)
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
        "-I" + str(root / "runtime/include"), "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
    assert run(binary).stdout == expected
    assert len(json.loads(run(tools, "tests", main, *arguments).stdout)["tests"]) == 1
    run(tools, "lint", main, *arguments)
    formatted = run(tools, "fmt", main).stdout
    formatted_file = Path(temporary) / "formatted.tp"
    formatted_file.write_text(formatted)
    assert run(tools, "fmt", formatted_file).stdout == formatted

    common_bytes = common.read_bytes()
    for mode in ("--emit-llvm", "--emit-object", "--emit-executable"):
        run(compiler, main, mode, "-o", common, *arguments, failure=True, contains="must not overwrite a source module")
        assert common.read_bytes() == common_bytes
    common_alias = project / "same-source.tp"
    common_alias.hardlink_to(common)
    run(compiler, main, "-o", common_alias, *arguments, failure=True, contains="must not overwrite")
    common_alias.unlink()

    cache = Path(temporary) / "cache"
    h = ["--compiler", compiler, "--tools", tools, *arguments]
    run(hiss, "build", main, "-o", binary, "--cache-dir", cache, *h, contains="BUILD ")
    run(hiss, "build", main, "-o", binary, "--cache-dir", cache, *h, contains="FRESH ")
    common.write_text(common.read_text().replace('return "one"', 'return "two"'))
    run(hiss, "build", main, "-o", binary, "--cache-dir", cache, *h, contains="BUILD ")
    assert run(binary).stdout == "two\n31\n37\n"
    left_header.write_text(left_header.read_text().replace("return 31", "return 32"))
    run(hiss, "run", main, "-o", binary, "--cache-dir", cache, *h, contains="BUILD ")
    assert run(binary).stdout == "two\n32\n37\n"
    protected = common.read_bytes()
    run(hiss, "build", main, "-o", common, *h, failure=True, contains="must not overwrite")
    assert common.read_bytes() == protected
    run(hiss, "build", main, "-o", common, "-l", "stdc++", *h, failure=True, contains="must not overwrite")
    assert common.read_bytes() == protected
    run(hiss, "check", main, *h)
    run(hiss, "test", main, *h, contains="1 passed; 0 failed")
    run(hiss, "lint", main, *h)
    run(hiss, "build", project, *h)
    assert (project / "main").is_file() and not (project / "common").exists()
    run(hiss, "test", project, *h, contains="2 passed; 0 failed")

    # A local enum named Result must not shadow the prelude in dependencies.
    write("standard.tp", """def read() -> Result[i64, str]:
    return Result.Ok(42)

def test() -> i64:
    match read():
        case Result.Ok(value):
            return value
        case Result.Err(_):
            return -1
""")
    shadow = write("shadow.tp", """import standard

enum Result[T]:
    Some(value: T)
    Empty

def main() -> None:
    found: Result[i64] = Result.Some(standard.test())
    match found:
        case Result.Some(value):
            print(value)
        case Result.Empty:
            print(0)
""")
    run(compiler, shadow, "-o", binary)
    assert run(binary).stdout == "42\n"

    bad = write("bad.tp", "def wrong() -> i32:\n    return True\n")
    bad_root = write("bad-main.tp", "import bad\ndef main() -> None:\n    return\n")
    run(compiler, bad_root, "--check", failure=True, contains=str(bad) + ":2:")
    run(tools, "lint", bad_root, failure=True, contains=str(bad) + ":2:")
    bad.write_text("def wrong() -> Slice[i32]:\n    values: Array[i32, 1] = [1]\n    return values[:]\n")
    run(compiler, bad_root, "--check", failure=True, contains=str(bad) + ":3:")
    bad.write_text("def wrong() -> i32:\n    return (1\n")
    run(compiler, bad_root, "--check", failure=True, contains=str(bad) + ":2:")
    bad.write_text('from common import change\ndef wrong() -> None:\n    buffer: auto = Buffer(1)\n    saved: auto = buffer\n    change(buffer)\n    print(saved.read(0))\n')
    run(compiler, bad_root, "--check", failure=True, contains="live read reference")
    bad.write_text('@extern("C")\ndef abs(value: i64) -> i64\n')
    bad_root.write_text('import pkg.left\nimport bad\ndef main() -> None:\n    return\n')
    run(compiler, bad_root, "--check", failure=True, contains="conflicting external declarations")
    print("module ELF/object/LLVM, C/C++ origins, shared ABI declarations, snapshots, generics, O0/O3, ASan/UBSan, source diagnostics, Hiss caches/entrypoints/tests and source overwrite guards passed")
