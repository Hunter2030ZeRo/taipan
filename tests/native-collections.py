"""Exercise collection ownership, variant layouts and byte I/O on the host."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(list(map(str, args)), cwd=base, capture_output=True, text=True, timeout=120)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
        assert "error[internal]" not in result.stderr


with tempfile.TemporaryDirectory(prefix="collections ", dir=work) as directory:
    base = Path(directory)
    os.environ.update(XDG_CACHE_HOME=str(base / "cache"), ASAN_OPTIONS="detect_leaks=1", UBSAN_OPTIONS="halt_on_error=1")
    binary, ir, probe = base / "run", base / "test.ll", base / "probe.tp"
    source = root / "tests/native-collections.tp"
    (base / "empty.bin").write_bytes(b"")
    expected = (bytes([255]) + bytes(4095) + bytes([128])) * 2
    if embedded:
        for _ in range(2):
            run(compiler, source, "--incremental", "-o", binary)
            run(binary)
            assert (base / "data.bin").read_bytes() == expected
    run(compiler, source, "--emit-llvm", "-o", ir)
    ir.write_text(re.sub(r"(?m)^(define .*) \{$", r"\1 sanitize_address {", ir.read_text()))
    run(clang, "-O0", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        ir, runtime, "-pthread", "-licuuc", "-licudata", "-lm", "-o", binary)
    run(binary)
    assert (base / "data.bin").read_bytes() == expected

    # This backend builds its own WebAssembly module, including LEB128
    # immediates. Check the bytes even on machines without a Wasm engine.
    if embedded:
        run(compiler, root / "examples/wasm-backend.tp", "-o", binary)
        run(binary)
        assert (base / "inc.wasm").read_bytes() == bytes.fromhex(
            "0061736d01000000 01060160017f017f 03020100 07070103696e630000 "
            "0a0e010c 002000 41807f6a 41ff7e6b 0b")

    header = "from std.collections import HashMap, Set\nimport std.fs as fs\ndef main() -> None:\n    "
    for body, error in [
        ("s: auto = Set[f64]()", "hash keys"),
        ("s: auto = Set[str]()\n    print(s[0])", "Set does not support indexing"),
        ("m: auto = HashMap[str, Buffer]()", "HashMap values"),
        ('fs.write_bytes("bad", "text")', "Buffer"),
        ('m: auto = HashMap[str, i32]()\n    b: auto = m\n    m["x"] = 7\n    print(len(b))', "live read reference"),
        ('s: auto = Set[str]()\n    b: auto = s\n    s.add("x")\n    print(len(b))', "live read reference"),
    ]:
        probe.write_text(header + body + "\n")
        run(compiler, "--check", probe, error=error)
    if embedded:
        probe.write_text(header + 'm: auto = HashMap[str, i32]()\n    print(m["missing"])\n')
        run(compiler, probe, "-o", binary)
        run(binary, error="HashMap key not found")
