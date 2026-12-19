"""Measure a Buffer body edit that preserves the contract seen by both callers."""
import argparse
import json
import os
from pathlib import Path
import statistics
import subprocess
import tempfile
import time


def source(edit):
    program = ["struct Packet:\n    data: Buffer\n"]
    for i in range(32):
        program.append(f"""
def fetch{i}(p: Packet) -> Buffer:
    if p.data.length() == {edit if i == 0 else 0}:
        return Buffer(2)
    return p.data

def read{i}(p: Packet) -> i64:
    return fetch{i}(p).length()
""")
    program.append("\ndef main() -> None:\n    p: auto = Packet(Buffer(3))\n")
    program.extend(f"    print(read{i}(p))\n" for i in range(32))
    return "".join(program)


def measure(root, compiler, baseline):
    env = dict(os.environ, XDG_CACHE_HOME=str(root / "cache"))
    main = root / "program.tp"
    binary = root / "program"
    builds = {"incremental": compiler, "full": compiler}
    if baseline:
        builds["previous"] = baseline
    samples = {name: [] for name in builds}
    for edit in range(6):
        main.write_text(source(edit))
        # Alternate order and leave the initial cache fill out of the means.
        for name in (builds if edit % 2 else reversed(builds)):
            flag = "--no-incremental" if name == "full" else "--incremental"
            start = time.perf_counter()
            result = subprocess.run([builds[name], main, flag, "--time-report", "-o", binary],
                                    capture_output=True, env=env, check=True, timeout=120)
            elapsed = (time.perf_counter() - start) * 1000
            stats = json.loads(result.stderr.split(b"taipanc timings: ")[-1])
            if name == "incremental":
                expected = (64, 1) if edit else (0, 65)
                assert (stats["ownership_hits"], stats["ownership_misses"]) == expected, stats
                assert stats["managed_proof_hits"] == stats["buffer_lifetime_hits"] == expected[0], stats
            expected_output = (b"2\n" if edit == 3 else b"3\n") + b"3\n" * 31
            assert subprocess.check_output([binary], timeout=10) == expected_output
            if edit:
                samples[name].append((elapsed, stats["analysis_ms"] + stats["memory_plan_ms"]))
    for name, rows in samples.items():
        total, memory = (statistics.mean(column) for column in zip(*rows))
        print(f"{name}: {total:.2f} ms total, {memory:.2f} ms analysis + planning")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("compiler", type=Path)
    parser.add_argument("--baseline", type=Path, help="previous compiler with --incremental support")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="taipan-ownership-") as directory:
        measure(Path(directory), args.compiler.resolve(), args.baseline and args.baseline.resolve())
