"""Exercise hosted standard streams, files and Result cleanup in a private directory."""
import errno
import os
from pathlib import Path
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")

program = rf'''import std.io as io
import std.fs as fs
from std.path import join, is_absolute

@no_alloc
def regular(name: str) -> bool:
    return fs.exists(name) and fs.is_file(name) and not fs.is_dir(name)

def check_lines() -> Result[None, i32]:
    first: auto = try io.read_line()
    assert(first == "α\0β\n")
    assert((try io.read_line()) == "\n")
    match io.read_line():
        case Result.Ok(_):
            assert(False)
        case Result.Err(code):
            assert(code == {errno.EILSEQ})
    return io.write(first)

def streams() -> Result[None, i32]:
    try check_lines()
    tail: auto = try io.read_all()
    assert(tail == "끝\nlast")
    assert((try io.read_line()) == "")
    assert((try io.read_all()) == "")
    try io.write_line(tail)
    try io.write_error("err\0or")
    return io.flush()

def read_twice(name: str) -> Result[str, i32]:
    saved: auto = try fs.read_text("fixture")
    assert(len(saved) == 4096 and saved[-1] == "🙂")
    text: auto = try fs.read_text(name)
    return Result.Ok(text)

def bad_inputs(name: str) -> None:
    match fs.write_text(name + "\0suffix", "wrong file"):
        case Result.Ok(_):
            assert(False)
        case Result.Err(error):
            assert(error == {errno.EINVAL})
    assert(not fs.exists(name + "\0suffix"))
    match fs.read_text("bad"):
        case Result.Ok(_):
            assert(False)
        case Result.Err(error):
            assert(error == {errno.EILSEQ})
    for i in range(32):
        match read_twice("missing"):
            case Result.Ok(_):
                assert(False)
            case Result.Err(error):
                assert(error == {errno.ENOENT})
        match read_twice(name):
            case Result.Ok(text):
                assert(text == "가\0나🙂")
            case Result.Err(_):
                assert(False)

def create(name: str) -> Result[None, i32]:
    try fs.write_text(name, "가\0")
    try fs.append_text(name, "나🙂")
    assert(regular(name))
    assert((try fs.file_size(name)) == 11)
    bad_inputs(name)
    return Result.Ok(None)

def move_and_remove(name: str, new_name: str) -> Result[None, i32]:
    try fs.rename(name, new_name)
    assert(not fs.exists(name) and regular(new_name))
    original: auto = try fs.read_text(new_name)
    try fs.write_text(new_name, "")
    assert((try fs.read_text(new_name)) == "")
    assert((try fs.file_size(new_name)) == 0)
    try fs.remove_file(new_name)
    assert(original == "가\0나🙂" and not fs.exists(new_name))
    return Result.Ok(None)

def files() -> Result[None, i32]:
    cwd: auto = try fs.current_dir()
    assert(is_absolute(cwd))
    folder: auto = join(cwd, "문서 샘플")
    try fs.make_dir(folder)
    assert(fs.exists(folder) and fs.is_dir(folder))
    name: auto = join(folder, "data.txt")
    try create(name)
    try move_and_remove(name, join(folder, "renamed.txt"))
    try fs.remove_dir(folder)
    assert(not fs.exists(folder))
    return Result.Ok(None)

def main() -> None:
    match streams():
        case Result.Ok(_):
            print("streams")
        case Result.Err(error):
            print(error)
    match files():
        case Result.Ok(_):
            print("files")
        case Result.Err(error):
            print(error)
'''


def run(*args, data=b"", error=None):
    result = subprocess.run(args, cwd=directory, input=data, capture_output=True, timeout=90,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "halt_on_error=1"})
    if error is None:
        assert result.returncode == 0, (args, result.returncode, result.stdout, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert b"internal compiler error" not in result.stderr
    return result


def exercise():
    result = run(binary, data="α\0β\n\n".encode() + b"\xff\n" + "끝\nlast".encode())
    assert result.stdout == "α\0β\n끝\nlast\nstreams\nfiles\n".encode(), result.stdout
    assert result.stderr == b"err\0or", result.stderr
    assert not (directory / "문서 샘플").exists()


with tempfile.TemporaryDirectory(prefix="text io ", dir=work) as temp:
    directory = Path(temp)
    (directory / "bad").write_bytes(b"\xf0\x9f")
    (directory / "fixture").write_bytes(b"x" * 4095 + "🙂".encode())
    source, ir, binary = [directory / name for name in ("main.tp", "main.ll", "program")]
    source.write_text(program)
    if embedded:
        for lto in ("off", "thin"):
            run(compiler, source, "--lto", lto, "-o", binary)
            exercise()
    run(compiler, source, "--emit-llvm", "-o", ir)
    link = [runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(clang, "-O3", ir, *link)
    exercise()
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        root / "runtime/src/file_system.c", root / "runtime/src/streams.c", root / "runtime/src/path.c",
        "-I", root / "runtime/include", "-I", root / "frontend/include", *link)
    exercise()

    source.write_text("import std.fs as fs\n@no_alloc\ndef f(path: str) -> Result[str, i32]:\n    return fs.read_text(path)\n")
    run(compiler, source, "--check", error=b"@no_alloc function may allocate")
    source.write_text("import std.io as io\ndef f() -> None:\n    io.read_line(1)\n")
    run(compiler, source, "--check", error=b"incorrect argument count")
    source.write_text("import std.fs as fs\ndef f() -> None:\n    fs.exists(12)\n")
    run(compiler, source, "--check", error=b"expected str")
