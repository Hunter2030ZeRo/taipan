"""Scope cleanup, observable release order, retained aliases and allocation audits."""
from pathlib import Path
import os
import resource
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert result.returncode == 0, (args, result.returncode, result.stdout, result.stderr)
    return result


def check(binary):
    result = run(binary)
    assert result.stdout == b"RAII passed\n" and not result.stderr, result


with tempfile.TemporaryDirectory(prefix="raii space ", dir=work) as temporary:
    directory = Path(temporary)
    source = root / "tests/native-raii.tp"
    audit = root / "tests/native-raii-audit.c"
    native, binary, ir, obj = [directory / name for name in ("audit.o", "program", "module.ll", "module.o")]
    run(clang, "-c", audit, "-o", native)
    for lto in ("off", "thin"):
        run(compiler, source, "--lto", lto, "--threads=4", "--link-object", native, "-o", binary)
        check(binary)
    runtime_sources = sorted((root / "runtime/src").glob("*.c"))
    common = [audit, *runtime_sources, "-DTAIPAN_AUDIT_ALLOCATIONS",
              "-I" + str(root / "runtime/include"), "-I" + str(root / "frontend/include"),
              "-Wl,--wrap=malloc", "-Wl,--wrap=calloc", "-Wl,--wrap=free", "-licuuc", "-licudata", "-lm"]
    for mode, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, source, mode, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, *common, "-o", binary)
            check(binary)
    # Compile every runtime source with sanitizers, as well as the native audit.
    for thin in (False, True):
        artifact = ir
        options = []
        if thin:
            artifact = directory / "thin.o"
            run(compiler, source, "--emit-object", "--lto=thin", "-o", artifact)
            options = ["-flto=thin", "-fuse-ld=lld"]
        run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            *options, artifact, *common, "-o", binary)
        check(binary)
print("RAII ELF/ThinLTO, LLVM/object O0/O3, release/allocation audit and ASan/UBSan passed")
