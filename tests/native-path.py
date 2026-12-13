"""Check length-delimited, lexical std.path operations against POSIX path semantics."""
from pathlib import Path
import os
import posixpath
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, text=True, timeout=60,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "halt_on_error=1"})
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert "internal compiler error" not in result.stderr, result.stderr
    return result.stdout


def literal(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"').replace("\0", "\\0") + '"'


program = """import std.path as p
from std.path import join as combine

@no_alloc
def absolute(path: str) -> bool:
    return p.is_absolute(path)

def check(path: str, base: str, folder: str, stem: str, ext: str, normal: str, rooted: bool) -> None:
    assert(p.base_name(path) == base)
    assert(p.dir_name(path) == folder)
    assert(p.stem(path) == stem)
    assert(p.extension(path) == ext)
    assert(p.normalize(path) == normal)
    assert(absolute(path) == rooted)

"""
# Split the literal-heavy cases so each function has a short cleanup path.
cases = []
for path in ("", ".", "..", "../..", "/", "//", "////", "/..", "//./../name",
             "a", "a/", "a//b", "a/./b/../.", "a/b/../../..", "../a/../b",
             ".env", "dir.with.dot/.env.local", "...hidden", "name.", "a.tar.gz",
             "한글/🙂.tp", "a\0b/c\0.d", "a\\b", "///a////././..//../끝//"):
    base = posixpath.basename(path)
    args = (path, base, posixpath.dirname(path), *posixpath.splitext(base), posixpath.normpath(path))
    cases.append(f"    check({', '.join(map(literal, args))}, {posixpath.isabs(path)})\n")

for parts in (("", ""), ("a", ""), ("dir/", "x"), ("a", "/b"), ("a", "", "b"),
              ("old", "//new", "한글", "끝.tp"), ("one\0", "two"), ("a", "b", "..")):
    cases.append(f"    assert(combine({', '.join(map(literal, parts))}) == {literal(posixpath.join(*parts))})\n")

for i, case in enumerate(cases):
    program += f"def case_{i}() -> None:\n{case}\n"
program += "def main() -> None:\n" + "".join(f"    case_{i}()\n" for i in range(len(cases)))
program += """    saved: auto = p.base_name(p.join("a", "name.tp"))
    current: str = saved
    for i in range(20):
        current = p.normalize(p.join(current, "..", "other.tp"))
    assert(current == "other.tp" and saved == "name.tp")
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="std path ", dir=work) as directory:
    source, ir, binary = [Path(directory) / name for name in ("main.tp", "path.ll", "program")]
    source.write_text(program)
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary) == "ok\n"
    run(compiler, source, "--emit-llvm", "-o", ir)
    link = [runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(clang, "-O3", ir, *link)
    assert run(binary) == "ok\n"
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        root / "runtime/src/path.c", "-I", root / "runtime/include", "-I", root / "frontend/include", *link)
    assert run(binary) == "ok\n"
    source.write_text("from std.path import normalize\n@no_alloc\ndef f(s: str) -> str:\n    return normalize(s)\n")
    run(compiler, source, "--check", error="@no_alloc function may allocate")
