"""LLVM/object/ELF target selection, Hiss cache separation and optional QEMU execution."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

compiler, hiss, work = [Path(arg).resolve() for arg in sys.argv[1:]]


def run(*args, error=None):
    result = subprocess.run(args, capture_output=True, timeout=60)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, result.stderr)
    return result


def check_elf(path, machine, kind):
    data = path.read_bytes()
    assert data[:6] == b'\x7fELF\x02\x01'
    assert struct.unpack_from('<HH', data, 16) == (kind, machine)
    if machine == 243:
        assert struct.unpack_from('<I', data, 48)[0] & 6 == 4  # LP64D
    if kind == 2:
        # No interpreter or dynamic segment. The executable is self-contained.
        pos = struct.unpack_from('<Q', data, 32)[0]
        size, count = struct.unpack_from('<HH', data, 54)
        assert count > 0
        assert all(struct.unpack_from('<I', data, pos + size*i)[0] not in (2, 3) for i in range(count))


names = run(compiler, '--list-targets').stdout.decode().splitlines()
assert {'native', 'x86_64-linux-gnu'} <= set(names)
with tempfile.TemporaryDirectory(prefix='cross targets ', dir=work) as directory:
    root = Path(directory)
    source, obj, binary = root/'main.tp', root/'main.o', root/'main'
    source.write_text('''def square(x: i64) -> i64:
    return x * x

def main() -> None:
    values: Array[i64, 3] = [1, 2, 3]
    print(square(8))
    print("Taipan\\0!")
    print('가')
    print(u64(18446744073709551615))
    print(-9223372036854775808)
    print(True)
    print(sum(values[::-1]))
    print(-7 // 3)
    print(int(7 / 2))
    assert(len("Taipan") == 6)
    last: usize = usize(len(values)) - 1
    assert(values[last] == 3)
    assert(values[isize(-1)] == 3)
    assert(usize(18446744073709551615) >> 63 == 1)
    assert(isize(-9223372036854775808) >> 63 == -1)
''')
    run(compiler, source, '--target=x86_64-linux-gnu', '-o', binary)
    expected = run(binary).stdout
    assert expected == '64\nTaipan\0!\n가\n18446744073709551615\n-9223372036854775808\nTrue\n6\n-3\n3\n'.encode()
    run(compiler, '--check', source, '--target=bad-target', error=b'unsupported target')
    run(compiler, '--check', source, '--target=', error=b'--target requires')
    run(hiss, 'run', source, '--target=aarch64-linux-gnu', error=b'--target requires')
    for arch, machine in [('aarch64', 183), ('riscv64', 243)]:
        name = arch + '-linux-gnu'
        if name not in names:
            print('skipped: LLVM/Clang build lacks', name)
            continue
        args = ['--target', name]
        run(compiler, '--check', source, *args)
        ir = run(compiler, '--emit-llvm', source, '--target=' + name).stdout
        assert ('target triple = "' + arch + '-unknown-linux-gnu"').encode() in ir
        run(compiler, '--emit-object', source, *args, '-o', obj)
        check_elf(obj, machine, 1)
        inputs = json.loads(run(compiler, '--build-inputs', source, *args).stdout)
        assert inputs['target'] == name
        assert any(p.endswith('taipan-' + name + '.o') for p in inputs['files'])
        assert not any(p.endswith(('libtaipan_runtime.a', 'Scrt1.o', 'libgcc.a')) for p in inputs['files'])
        qemu = shutil.which('qemu-' + arch)
        for lto in ('off', 'thin'):
            result = run(compiler, source, *args, '--lto', lto, '-o', binary)
            assert not result.stderr, result.stderr
            check_elf(binary, machine, 2)
            if qemu:
                assert run(qemu, binary).stdout == expected

        # Reusing the same output name for different targets must rebuild.
        build = [hiss, 'build', source, '--compiler', compiler, '--target=' + name, '-o', binary]
        assert b'BUILD' in run(*build).stderr
        assert b'FRESH' in run(*build).stderr
        check_elf(binary, machine, 2)
        run(hiss, 'explain', source, '--compiler', compiler, *args)
        other = root/'other.tp'
        other.write_text('def main() -> None:\n    assert(False)\n')
        run(compiler, other, *args, '-o', root/'assert')
        if qemu:
            run(qemu, root/'assert', error=b'Taipan runtime error')

        run(compiler, '--check', source, *args, '-lc', error=b'do not accept host')
        for text, reason in (
            ('import c "stdio.h" as c\n', b'header imports'),
            ('@extern("C")\ndef sample() -> i64\n', b'foreign declarations'),
            ('def main() -> None:\n    print(2.5)\n', b'floating-point print'),
            ('def main() -> None:\n    data: auto = Buffer(8)\n', b'lacks runtime support'),
        ):
            other.write_text(text)
            check = run(compiler, '--check', other, *args, error=reason)
            if 'Buffer(8)' in text:
                assert b'other.tp:2:' in check.stderr, check.stderr
            run(hiss, 'check', other, '--compiler', compiler, *args, error=reason)
        print(name, 'LLVM, object, static ELF, ThinLTO and Hiss passed.',
              'QEMU execution passed.' if qemu else 'QEMU unavailable.')
