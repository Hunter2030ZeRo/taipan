"""Validate version-backed copy reduction before LLVM optimization and native behavior."""
from pathlib import Path
import json
import re
import resource
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, small_stack=False):
    def limits():
        resource.setrlimit(resource.RLIMIT_STACK, (1024 * 1024, 1024 * 1024))
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=90,
                            preexec_fn=limits if small_stack else None)
    assert result.returncode == 0, (args, result.returncode, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="copy space ", dir=work) as temporary:
    directory = Path(temporary)
    source = root / "tests/native-copy.tp"
    ir, obj, binary = [directory / name for name in ("module.ll", "module.o", "program")]
    run(compiler, source, "--check")
    run(compiler, source, "--emit-llvm", "-o", ir)
    text = ir.read_text()
    expected_stores = {"shared": 1, "parameter": 1, "updated": 2, "branches": 1}
    counts = {}
    for name, expected in expected_stores.items():
        function = re.search(r"^define [^\n]* @" + name + r"\(.*?^}", text, re.M | re.S).group(0)
        counts[name] = len(re.findall(r"store \[4 x i32\]", function))
        assert counts[name] == expected, (name, counts[name], function)
    # A TIR read after a loop can forward an LLVM PHI inside that loop. Its
    # shared snapshot store must stay after the loop, rather than repeat with it.
    function = re.search(r"^define [^\n]* @after_loop\(.*?^}", text, re.M | re.S).group(0)
    blocks, label = {}, "entry"
    for line in function.splitlines()[1:]:
        match = re.match(r"^([A-Za-z0-9_.]+):", line)
        if match:
            label = match.group(1)
        blocks.setdefault(label, []).append(line)
    edges = {label: re.findall(r"\blabel %([A-Za-z0-9_.]+)", "\n".join(lines)) for label, lines in blocks.items()}
    copies = [label for label, lines in blocks.items() if any("store [2 x i32]" in line for line in lines)]
    assert copies
    for label in copies:
        pending, visited = list(edges[label]), set()
        while pending:
            target = pending.pop()
            assert target != label, "array snapshot was hoisted into a loop"
            if target not in visited:
                visited.add(target)
                pending += edges.get(target, [])
    metrics = {"array_bytes": 16, "aggregate_stores_before_llvm_optimization": counts,
               "note": "static stores in the named fixture functions; not a whole-program timing claim"}
    (work / "copy-metrics.json").write_text(json.dumps(metrics, indent=2) + "\n")
    if embedded:
        run(compiler, source, "-o", binary)
        assert run(binary, small_stack=True).stdout == "32\n"
    for flag, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, source, flag, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, runtime, "-licuuc", "-licudata", "-o", binary)
            assert run(binary, small_stack=True).stdout == "32\n"
    runtime_sources = sorted((root / "runtime/src").glob("*.c"))
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *runtime_sources, "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
        "-licuuc", "-licudata", "-lm", "-o", binary)
    assert run(binary).stdout == "32\n"
    print(f"aggregate stores {counts}; native aliases, mutation snapshots, raw writes, branches, nested loops, O0/O3 and ASan/UBSan passed")
