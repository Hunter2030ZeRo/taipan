"""Reproducible wall-time/stage-time comparison; no timing assertions in tests."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument('compiler', type=Path)
parser.add_argument('--repeats', type=int, default=3)
parser.add_argument('--threads', type=int, default=4)
parser.add_argument('--output', type=Path)
args = parser.parse_args()
assert args.repeats > 0 and args.threads > 0
compiler = args.compiler.resolve()
results = []
with tempfile.TemporaryDirectory(prefix='taipan compile benchmark ') as temporary:
    directory = Path(temporary)
    for size, functions, steps in [('small', 4, 4), ('medium', 32, 24), ('large', 128, 48)]:
        text = ''
        for i in range(functions):
            text += f'def work{i}(a: i64) -> i64:\n    x: i64 = a\n'
            text += ''.join(f'    x = (x ^ {j}) + 1\n' for j in range(steps))
            text += '    return x\n'
        text += 'def main() -> None:\n    data: Buffer = Buffer(1)\n    seed: i64 = i64(data.read(0))\n    total: i64 = 0\n'
        text += ''.join(f'    total = total + work{i}(seed)\n' for i in range(functions))
        text += '    print(total)\n'
        source = directory / f'{size}.tp'
        source.write_text(text)
        expected = 0
        for j in range(steps):
            expected = (expected ^ j) + 1
        expected = str(expected * functions).encode() + b'\n'
        for lto in ('off', 'thin'):
            for threads in (1, args.threads):
                samples = []
                for repeat in range(args.repeats):
                    binary = directory / 'program'
                    start = time.perf_counter()
                    result = subprocess.run([str(compiler), str(source), '--no-incremental', '--threads', str(threads), '--lto', lto,
                        '--time-report', '-o', str(binary)], capture_output=True, timeout=120)
                    assert result.returncode == 0, result.stderr.decode()
                    wall = (time.perf_counter() - start) * 1000
                    stats = [json.loads(line.removeprefix('taipanc timings: ')) for line in result.stderr.decode().splitlines() if line.startswith('taipanc timings: ')]
                    assert len(stats) == 1, result.stderr
                    assert subprocess.run([str(binary)], capture_output=True, check=True).stdout == expected
                    samples.append({'wall_ms': wall, **stats[0]})
                results.append({'size': size, 'functions': functions, 'steps': steps, 'lto': lto, 'threads': threads,
                    'median': {key: statistics.median(sample[key] for sample in samples) for key in samples[0] if key != 'thin_lto'}, 'samples': samples})
report = {'compiler': str(compiler), 'repeats': args.repeats, 'results': results,
    'scope': 'Synthetic checked-integer functions. Wall time includes subprocess startup and ELF linking. No claim about all workloads.'}
text = json.dumps(report, indent=2)
if args.output:
    args.output.write_text(text + '\n')
    for row in results:
        m = row['median']
        print(f"{row['size']:6} lto={row['lto']:4} limit={row['threads']} wall={m['wall_ms']:.2f}ms analysis={m['analysis_ms']:.2f}ms workers={m['analysis_threads']:g} units={m['codegen_units']:g}")
    print('Full measurements:', args.output)
else:
    print(text)
