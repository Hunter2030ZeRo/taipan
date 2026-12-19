"""Compare the cost of editing one function in a five-module Taipan program."""
import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument("compiler", type=Path)
parser.add_argument("--repeats", type=int, default=5, choices=range(1, 10))
args = parser.parse_args()
compiler = args.compiler.resolve()


def measure(root, count, steps):
    def function(i):
        body = "".join(f"    x = (x ^ {j}) + 1\n" for j in range(steps))
        return f"def work{i}(a: i64) -> i64:\n    x: i64 = a\n{body}    return x\n"

    for m in range(4):
        (root / f"m{m}.tp").write_text("".join(function(i) for i in range(m, count, 4)))
    source = root / "main.tp"
    imports = "".join(f"import m{m}\n" for m in range(4))
    calls = "".join(f"    total = total + m{i % 4}.work{i}(0)\n" for i in range(count))
    source.write_text(imports + "def main() -> None:\n    total: i64 = 0\n" + calls + "    print(total)\n")
    binary = root / "program"
    env = dict(os.environ, XDG_CACHE_HOME=str(root / "cache"))
    times = {"cold": [], "edit": [], "full": [], "warm": []}

    def build(mode):
        flag = "--no-incremental" if mode == "full" else "--incremental"
        start = time.perf_counter()
        process = subprocess.run([compiler, source, flag, "--time-report", "-o", binary],
                                 capture_output=True, text=True, env=env, check=True, timeout=120)
        times[mode].append((time.perf_counter() - start) * 1000)
        stats = json.loads(process.stderr.split("taipanc timings: ")[-1])
        if mode == "full":
            assert not any(stats[key] for key in ("parse_hits", "parse_misses", "semantic_hits",
                                                  "tir_hits", "local_proof_hits", "llvm_ir_hits")), stats
        if mode in ("warm", "edit"):
            changed = int(mode == "edit")
            assert stats["parse_hits"] == 5 - changed, stats
            assert stats["local_proof_hits"] == count + 1 - changed, stats
            for key in ("semantic_hits", "tir_hits", "llvm_ir_hits"):
                assert stats[key] == count - changed, stats
        if mode == "edit":
            assert stats["module_hits"] == 4 and stats["function_misses"] == 1, stats
        if mode == "warm":
            assert stats["module_hits"] == 5 and stats["function_hits"] == count + 1, stats
        return subprocess.check_output([binary], timeout=10)

    build("cold")
    module = root / "m0.tp"
    original = module.read_text()
    for edit in range(1, args.repeats + 1):
        # Each edit is new and keeps all following source offsets stable.
        module.write_text(original.replace("^ 0", f"^ {edit}", 1))
        results = [build(mode) for mode in ("edit", "full", "warm")]
        assert results[0] == results[1] == results[2]
    print(count + 1, "functions, mean ms", {k: round(statistics.mean(v), 2) for k, v in times.items()})


for count, steps in [(32, 24), (128, 48)]:
    with tempfile.TemporaryDirectory(prefix="taipan-edit-") as tmp:
        measure(Path(tmp), count, steps)
