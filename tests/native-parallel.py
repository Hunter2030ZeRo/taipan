"""Adaptive compiler threads, real ThinLTO, deterministic results and Hiss cache."""
from pathlib import Path
import json
import os
import resource
import subprocess
import sys
import tempfile

compiler, hiss, tools, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains.encode() in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


def report(result):
    lines = result.stderr.decode().splitlines()
    entries = [json.loads(line.removeprefix('taipanc timings: ')) for line in lines if line.startswith('taipanc timings: ')]
    assert len(entries) == 1, result.stderr
    return entries[0]


with tempfile.TemporaryDirectory(prefix='parallel thin space ', dir=work) as temporary:
    directory = Path(temporary)
    binary = directory / 'program'
    for name in ('characters.tp', 'values.tp', 'enum.tp', 'slices.tp', 'managed-structs.tp', 'modules/main.tp', 'range.tp'):
        source = root / 'examples' / name
        run(compiler, source, '--threads=1', '-o', binary)
        expected = run(binary).stdout
        for threads in (1, 4):
            stats = report(run(compiler, source, '--lto=thin', '--threads', threads, '--time-report', '-o', binary))
            assert stats['thin_lto'] and stats['thread_limit'] == threads
            assert stats['analysis_threads'] <= threads and stats['link_threads'] <= threads
            assert binary.read_bytes().startswith(b'\x7fELF')
            assert run(binary).stdout == expected, name
    tiny = root / 'examples/characters.tp'
    stats = report(run(compiler, tiny, '--lto=thin', '--threads=8', '--time-report', '-o', binary))
    assert stats['analysis_threads'] == stats['codegen_units'] == stats['link_threads'] == 1, stats

    source = directory / 'large.tp'
    body = []
    for i in range(64):
        body.append(f'def work{i}(a: i64) -> i64:\n    x: i64 = a\n')
        body += [f'    x = (x ^ {j}) + 1\n' for j in range(48)]
        body.append('    return x\n')
    body.append('def main() -> None:\n    data: Buffer = Buffer(1)\n    seed: i64 = i64(data.read(0))\n    total: i64 = 0\n')
    body += [f'    total = total + work{i}(seed)\n' for i in range(64)]
    body.append('    print(total)\n')
    source.write_text(''.join(body))
    expected_reports = []
    for threads in (1, 4):
        # Give both budgets the same cold workload. The second pass has
        # all 64 scalar dependencies and the Buffer owner in the cache.
        os.environ['XDG_CACHE_HOME'] = str(directory / f'cache-{threads}')
        args = (compiler, source, '--threads', threads, '--time-report', '-o', binary)
        stats = report(run(*args))
        assert stats['ownership_misses'] == 65 and stats['ownership_hits'] == 0, stats
        assert (stats['analysis_threads'] > 1) == (threads > 1), stats
        expected_reports.append(run(binary).stdout)
        warm = report(run(*args))
        assert warm['ownership_hits'] == 65 and warm['ownership_misses'] == 0, warm
        assert warm['analysis_threads'] == 1 and run(binary).stdout == expected_reports[-1], warm
    assert expected_reports[0] == expected_reports[1]
    expected = expected_reports[0]
    ir_outputs = []
    for threads in (1, 4):
        ir = directory / f'normal-{threads}.ll'
        run(compiler, source, '--emit-llvm', '--threads', threads, '-o', ir)
        ir_outputs.append(ir.read_bytes())
        stats = report(run(compiler, source, '--lto=thin', '--threads', threads, '--time-report', '-o', binary))
        assert (stats['codegen_units'] > 1) == (threads > 1), stats
        assert stats['codegen_units'] <= stats['link_threads'] <= threads, stats
        assert run(binary).stdout == expected
    assert ir_outputs[0] == ir_outputs[1], 'parallel analysis changed LLVM IR'

    # LTO object output really contains bitcode with a module summary, and can
    # participate in an external Clang/LLD ThinLTO link with other objects.
    bitcode = directory / 'thin.o'
    run(compiler, source, '--emit-object', '--lto=thin', '-o', bitcode)
    assert bitcode.read_bytes().startswith(b'BC\xc0\xde')
    summary = run('llvm-bcanalyzer', '--dump', bitcode).stdout
    assert b'GLOBALVAL_SUMMARY_BLOCK' in summary
    run(clang, '-flto=thin', '-fuse-ld=lld', bitcode, runtime, '-licuuc', '-licudata', '-o', binary)
    assert run(binary).stdout == expected

    # Cross-input optimization and native + bitcode mixing, including bridge state.
    native = directory / 'external.c'
    native.write_text('int external_add(int x) { return x + 2; }\n')
    external = directory / 'external.o'
    run(clang, '-flto=thin', '-O2', '-c', native, '-o', external)
    ffi = directory / 'ffi.tp'
    ffi.write_text('@extern("C")\ndef external_add(x: i32) -> i32\ndef main() -> None:\n    unsafe:\n        print(external_add(40))\n')
    run(compiler, ffi, '--lto=thin', '--threads=4', '--link-object', external, '-o', binary)
    assert run(binary).stdout == b'42\n'
    header = directory / 'native.h'
    header.write_text('static int state;\nstatic inline int advance(void) { return ++state; }\n')
    ffi.write_text('import c "native.h" as c\ndef main() -> None:\n    unsafe:\n        print(c.advance())\n        print(c.advance())\n')
    run(compiler, ffi, '--lto=thin', '--threads=4', '-o', binary)
    assert run(binary).stdout == b'1\n2\n'

    # Force partitioning while retaining a shared C static and immutable string.
    mixed = directory / 'mixed-large.tp'
    text = source.read_text().replace('def main() -> None:', 'def main() -> None:\n    print(label())\n    unsafe:\n        print(c.advance())\n        print(c.advance())')
    mixed.write_text('import c "native.h" as c\ndef label() -> str:\n    return "shared"\n' + text)
    stats = report(run(compiler, mixed, '--lto=thin', '--threads=4', '--time-report', '-o', binary))
    assert stats['codegen_units'] > 1, stats
    assert run(binary).stdout == b'shared\n1\n2\n' + expected
    cpp = directory / 'cpp-large.tp'
    (directory / 'native.hpp').write_text('inline int advance() { static int state; return ++state; }\n')
    cpp.write_text(mixed.read_text().replace('import c "native.h"', 'import cpp "native.hpp"'))
    stats = report(run(compiler, cpp, '--lto=thin', '--threads=4', '--time-report', '-o', binary))
    assert stats['codegen_units'] > 1, stats
    assert run(binary).stdout == b'shared\n1\n2\n' + expected
    assembly = directory / 'assembly-large.tp'
    (directory / 'assembly.h').write_text('static int state;\nstatic inline int advance(void) { __asm__ volatile("" ::: "memory"); return ++state; }\n')
    assembly.write_text(mixed.read_text().replace('"native.h"', '"assembly.h"'))
    stats = report(run(compiler, assembly, '--lto=thin', '--threads=4', '--time-report', '-o', binary))
    assert stats['codegen_units'] == 1, stats
    assert run(binary).stdout == b'shared\n1\n2\n' + expected

    managed = root / 'examples/managed-structs.tp'
    run(compiler, managed, '--emit-object', '--lto=thin', '-o', bitcode)
    run(clang, '-O1', '-g', '-flto=thin', '-fuse-ld=lld', '-fsanitize=address,undefined', bitcode,
        *sorted((root / 'runtime/src').glob('*.c')), '-I', root / 'runtime/include', '-I', root / 'frontend/include',
        '-licuuc', '-licudata', '-o', binary)
    assert run(binary).stdout == b'FIRST\n7\nSECOND\n9\n9\n'

    # Checked arithmetic still traps after cross-unit optimization.
    overflow = directory / 'overflow.tp'
    overflow.write_text('def add(a: i8) -> i8:\n    return a + 1\ndef main() -> None:\n    print(add(127))\n')
    run(compiler, overflow, '--lto=thin', '--threads=4', '-o', binary)
    run(binary, failure=True, contains='overflow')

    # Existing Hiss cache keys must distinguish LTO and compiler settings.
    arguments = ['--compiler', compiler, '--tools', tools, '-o', binary]
    run(hiss, 'build', source, '--threads=4', '--lto=off', *arguments, contains='BUILD')
    run(hiss, 'build', source, '--threads=4', '--lto=thin', '--time-report', *arguments, contains='BUILD')
    run(hiss, 'build', source, '--threads=4', '--lto=thin', '--time-report', *arguments, contains='FRESH')
    assert run(binary).stdout == expected
    tests = directory / 'test.tp'
    tests.write_text('@test\ndef check() -> None:\n    assert(1 + 2 == 3)\n')
    run(hiss, 'test', tests, '--threads=4', '--lto=thin', '--compiler', compiler, '--tools', tools, contains='1 passed')
    for option in ('--threads=0', '--threads=257', '--threads=no', '--lto=full'):
        run(compiler, tiny, option, '-o', binary, failure=True)
    print('adaptive threads, real ThinLTO summaries/ELF, interop and Hiss cache passed')
