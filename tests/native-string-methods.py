"""Python string methods, Vec[str] ownership and native cleanup."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, timeout=60, text=True,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1", "UBSAN_OPTIONS": "halt_on_error=1"})
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
    return result.stdout


def literal(value):
    if not isinstance(value, str):
        return str(value)
    escapes = {"\0": r"\0", "\n": r"\n", "\r": r"\r", "\t": r"\t", '"': r'\"', "\\": "\\\\"}
    return '"' + "".join(escapes.get(char, char) for char in value) + '"'


def cases():
    for method in ("split", "rsplit", "splitlines", "rfind"):
        yield f"def test_{method}() -> None:"
        if method in ("split", "rsplit"):
            inputs = [
                ("", ()), ("", (",",)), (" \t\n\u3000", (None, 0)),
                ("a\x1c나\u00a0🙂\u2002x", ()), ("  a \t b  ", (None, 0)),
                ("  a \t b  ", (None, 1)), (" a  b c ", (None, -2)),
                (",a,,b,", (",",)), ("aaaaa", ("aa", 1)), ("aaa", ("aa",)),
                ("🙂한🙂한", ("🙂한", 0)), ("a한🙂b한🙂", ("한🙂", 1)),
                ("x\0\0y\0", ("\0",)), ("x", ("long",)), ("1.2.3", (".", -1)),
            ]
        elif method == "splitlines":
            inputs = [(s, args) for args in ((), (True,)) for s in (
                "", "\n", "a\r\n\n나\r", "\v\f\x1c\x1d\x1e\x1f\x85\u2028\u2029\0끝",
            )]
        else:
            inputs = [
                ("aaa", ("aa",)), ("x가🙂가", ("가", -3)), ("x가🙂가", ("가", 1, -1)),
                ("abc", ("",)), ("abc", ("", 4)), ("가", ("", 1, 0)),
                ("x\0🙂\0", ("\0", -9, 99)), ("x", ("xxx",)),
            ]
        for text, args in inputs:
            expected = getattr(text, method)(*args)
            expr = f"{literal(text)}.{method}({', '.join(map(literal, args))})"
            if method == "rfind":
                yield f"    assert({expr} == {expected})"
            else:
                yield f"    check({expr}, {len(expected)}, {literal('🙂|'.join(expected))})"
        yield ""


prefix = r"""
def check(fields: Vec[str], count: i64, expected: str) -> None:
    assert(len(fields) == count)
    assert("🙂|".join(fields) == expected)

def words(s: str) -> Vec[str]:
    return s.split()
"""

main = r"""
def main() -> None:
    test_split()
    test_rsplit()
    test_splitlines()
    test_rfind()
    check("  a  b  c".split(maxsplit=1), 2, "a🙂|b  c")
    check("a:b:c".rsplit(maxsplit=1, sep=":"), 2, "a:b🙂|c")
    check("a\r\nb".splitlines(keepends=True), 2, "a\r\n🙂|b")
    fields: auto = words("abc " + "def")
    saved: auto = "\0".join(fields)
    fields[0] = "new"
    fields.append("end")
    assert(saved == "abc\0def")
    assert("".join(fields) == "newdefend")
    for i in range(30):
        fields = "a::b::c".split("::", maxsplit=1)
        assert(fields.pop() == "b::c")
        assert("".join(fields) == "a")
    print("ok")
"""

with tempfile.TemporaryDirectory(prefix="string methods ", dir=work) as directory:
    binary, ir, source = [Path(directory) / name for name in ("main", "methods.ll", "main.tp")]
    source.write_text(prefix + "\n".join(cases()) + main)
    run(compiler, source, "--emit-llvm", "-o", ir)
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary) == "ok\n"
    link = ["-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    run(clang, "-O3", ir, runtime, *link)
    assert run(binary) == "ok\n"
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
        "-I" + str(root / "runtime/include"), *link)
    assert run(binary) == "ok\n"
    source.write_text('def main() -> None:\n    v: auto = "x y".split()\n    alias: auto = v\n'
                      '    v.append("z")\n    print(" ".join(alias))\n')
    run(compiler, source, "--check", error="live read")
    source.write_text('def main() -> None:\n    sep: auto = ""\n    print(len("x".rsplit(sep)))\n')
    run(compiler, source, "--emit-llvm", "-o", ir)
    run(clang, ir, runtime, *link)
    run(binary, error="empty separator")
