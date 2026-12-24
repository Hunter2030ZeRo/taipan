"""Native ABI, diagnostics, tools, and header-cache integration checks."""
import json
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys
import tempfile

compiler, tools, hiss, clang, runtime, fixtures, work = map(Path, sys.argv[1:])
compiler, tools, hiss, clang, runtime, fixtures, work = [p.resolve() for p in (compiler, tools, hiss, clang, runtime, fixtures, work)]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, success=True, text=None, env=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=60, env=env)
    if (result.returncode == 0) != success:
        raise AssertionError(f"{args}: exit {result.returncode}\n{result.stdout}\n{result.stderr}")
    if text is not None and text not in result.stdout + result.stderr:
        raise AssertionError(f"{args}: missing {text!r}\n{result.stdout}\n{result.stderr}")
    return result


with tempfile.TemporaryDirectory(prefix="foreign space ", dir=work) as temporary:
    directory = Path(temporary)
    shutil.copytree(fixtures, directory, dirs_exist_ok=True)
    source = directory / "main.tp"
    native = directory / "native.o"
    run(clang, "-fPIC", "-c", directory / "values.c", "-o", native)
    output = directory / "program"
    run(compiler, source, "--link-object", native, "-o", output)
    run(output, text="foreign calls passed\n")
    for mode, suffix in (("--emit-llvm", ".ll"), ("--emit-object", ".o")):
        artifact = directory / ("module" + suffix)
        executable = directory / ("linked" + suffix)
        run(compiler, source, mode, "-o", artifact)
        run(clang, "--driver-mode=g++", artifact, native, runtime, "-licuuc", "-licudata", "-o", executable)
        run(executable, text="foreign calls passed\n")

    inputs = json.loads(run(compiler, "--build-inputs", source, "--link-object", native).stdout)
    assert inputs["cacheable"]
    for dependency in (directory / "values.h", directory / "nested/config.h", native):
        assert str(dependency.resolve()) in inputs["files"], dependency
    assert all(Path(p).is_file() and Path(p).is_absolute() for p in inputs["files"])
    assert not any("taipan-import-" in p for p in inputs["files"])
    assert any(p.endswith("/string.h") for p in inputs["files"])

    run(tools, "lint", source)
    tests = json.loads(run(tools, "tests", source).stdout)
    assert [entry["name"] for entry in tests["tests"]] == ["foreign_test"]
    run(hiss, "check", "--compiler", compiler, source)
    run(hiss, "lint", "--tools", tools, source)
    run(hiss, "test", "--compiler", compiler, "--tools", tools, "--link-object", native, source, text="1 passed; 0 failed")
    formatted = run(tools, "fmt", source).stdout
    formatted_source = directory / "formatted.tp"
    formatted_source.write_text(formatted)
    assert run(tools, "fmt", formatted_source).stdout == formatted

    invalid = {
        "safe": ('import c "values.h" as c\ndef main() -> None:\n    c.add(1, 2)\n', "FFI call requires unsafe"),
        "variadic": ('import c "values.h" as c\ndef main() -> None:\n    unsafe:\n        c.variadic(1)\n', "variadic functions"),
        "record": ('import c "values.h" as c\ndef main() -> None:\n    unsafe:\n        c.by_value(1)\n', "not yet representable"),
        "overload": ('import cpp "values.hpp" as c\ndef main() -> None:\n    unsafe:\n        c.native.overloaded(1)\n', "overload selection"),
        "escape": ('import c "values.h" as c\ndef f() -> i32*:\n    value: i32 = 1\n    unsafe:\n        return c.identity(&value)\n', "function-local storage"),
        "indirect": ('import c "values.h" as c\ndef f(p: i32**) -> None:\n    value: i32 = 1\n    unsafe:\n        c.remember(p, &value)\n', "indirect store or pointer call"),
        "opaque": ('import c "values.h" as c\ndef main() -> None:\n    unsafe:\n        handle: auto = c.create()\n        value: auto = *handle\n', "cannot be dereferenced"),
        "writable_string": ('import c "string.h" as c\ndef main() -> None:\n    text: str = "hello"\n    unsafe:\n        c.strcpy(text, "a")\n', "got str"),
        "no_alloc": ('@extern("C")\ndef f() -> None\n@no_alloc\ndef main() -> None:\n    unsafe:\n        f()\n', "may allocate"),
        "missing": ('import c "does-not-exist.h" as c\n', "cannot import"),
    }
    for name, (content, message) in invalid.items():
        path = directory / (name + ".tp")
        path.write_text(content)
        run(compiler, "--check", path, success=False, text=message)

    nul = directory / "nul.tp"
    nul.write_text('import c "stdio.h" as c\ndef main() -> None:\n    text: str = "a\\0b"\n    unsafe:\n        c.puts(text)\n')
    run(compiler, nul, "-o", output)
    run(output, success=False, text="embedded NUL")

    throws = directory / "throws.tp"
    throws.write_text('import cpp "values.hpp" as cpp\ndef main() -> None:\n    unsafe:\n        cpp.native.throws()\n')
    run(compiler, throws, "-o", output)
    run(output, success=False, text="C++ exception crossed a foreign call")

    # Calls in a loop must not allocate argument cells on each iteration's stack.
    loop = directory / "loop.tp"
    loop.write_text('import c "values.h" as c\ndef main() -> None:\n    total: i64 = 0\n    unsafe:\n        for i in range(100000):\n            total = total + c.wide(i)\n    assert(total == 4999950000)\n')
    run(compiler, loop, "-o", output)
    previous_limit = resource.getrlimit(resource.RLIMIT_STACK)
    resource.setrlimit(resource.RLIMIT_STACK, (512 * 1024, previous_limit[1]))
    try:
        run(output)
    finally:
        resource.setrlimit(resource.RLIMIT_STACK, previous_limit)

    # Rescan headers on every Hiss build, including transitive headers and defines.
    probe = directory / "probe.tp"
    probe.write_text('import c "values.h" as c\ndef main() -> None:\n    unsafe:\n        print(c.add(20, 20))\n')
    command = (hiss, "run", "--compiler", compiler, probe)
    run(*command, text="BUILD ")
    run(*command, text="FRESH ")
    config = directory / "nested/config.h"
    config.write_text("#pragma once\n#ifndef FOREIGN_OFFSET\n#define FOREIGN_OFFSET 3\n#endif\n")
    result = run(*command, text="BUILD ")
    assert result.stdout == "43\n", result
    result = run(*command, "-D", "FOREIGN_OFFSET=2", text="BUILD ")
    assert result.stdout == "42\n", result
    run(*command, "-DFOREIGN_OFFSET=2", text="FRESH ")
    before = probe.with_suffix("").read_bytes()
    config.write_text("#error controlled header failure\n")
    result = run(*command, success=False, text="cannot import")
    assert "FRESH " not in result.stderr
    assert probe.with_suffix("").read_bytes() == before
    config.write_text("#pragma once\n#define FOREIGN_OFFSET 0\n")

    # A native library can be selected explicitly. Untracked -l lookup disables caching.
    library = directory / "libforeign.so"
    run(clang, "-fPIC", "-shared", directory / "values.c", "-o", library)
    environment = dict(os.environ, LD_LIBRARY_PATH=str(directory))
    command = (hiss, "run", "--compiler", compiler, source, "-L", directory, "-lforeign")
    run(*command, env=environment, text="foreign calls passed")
    result = run(*command, env=environment, text="building without cache")
    assert "FRESH " not in result.stderr

    # Missing foreign tools cannot invalidate programs which have no foreign imports.
    plain = directory / "plain.tp"
    plain.write_text("def main() -> None:\n    print(1)\n")
    environment = dict(os.environ, TAIPAN_INTEROP="/missing/importer")
    run(compiler, plain, "-o", output, env=environment)
    run(compiler, probe, "-o", output, env=environment, success=False, text="cannot import")
print("native C/C++ ABI, foreign diagnostics, frontend tools and Hiss dependency checks passed")
