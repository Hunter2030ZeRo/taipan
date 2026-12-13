"""Python-shaped builtins, checked boundaries and runtime dependency isolation."""
from pathlib import Path
import os
import resource
import subprocess
import sys
import tempfile

compiler, tools, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains.encode() in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="builtins space ", dir=work) as temporary:
    directory = Path(temporary)
    source, binary, ir, obj = [directory / name for name in ("main.tp", "program", "main.ll", "main.o")]
    definitions = '''def marker(value: i64) -> i64:
    print(value)
    return value

@no_alloc
def same(value: str) -> str:
    return str(value)

@no_alloc
def flag(value: bool) -> str:
    return str(value)

def dynamic_abs(value: i64) -> i64:
    return abs(value)

def dynamic_ord(value: str) -> i64:
    return ord(value)

def dynamic_chr(value: i64) -> str:
    return chr(value)

def subtotal(values: Slice[i32]) -> i32:
    return sum(values)

'''
    definitions += r'''def check_format() -> None:
    assert(str() == "" and str(None) == "None")
    assert(flag(True) == "True" and flag(False) == "False")
    assert(str('가') == "가" and str("a\0b") == "a\0b")
    assert(str(2.75) == "2.75" and str(f32(-2.5)) == "-2.5")
    assert(str(-0.0) == "-0" and str(1.0 / 0.0) == "inf")
    assert(float(str(1.2345678901234567)) == 1.2345678901234567)
    assert(f32(float(str(f32(1.23456789)))) == f32(1.23456789))
    assert(bin(0) == "0b0" and oct(0) == "0o0" and hex(0) == "0x0")
    assert(int(hex(-123), 0) == -123 and int(bin(-123), 0) == -123)
    formatted: str = str(123)
    retained: str = same(formatted)
    formatted = hex(100)
    assert(retained == "123" and formatted == "0x64")
    for index in range(32):
        formatted = same(str(index))
        assert(int(formatted) == index)

'''
    body = r'''assert(int() == 0 and float() == 0.0 and not bool())
assert(int(True) == 1 and int(False) == 0 and float(True) == 1.0)
assert(int(-2.75) == -2 and int(2.75) == 2 and int('가') == 44032)
assert(float(7) == 7.0)
assert(abs(-4) == 4 and abs(4) == 4 and dynamic_abs(-5) == 5)
assert(abs(-2.5) == 2.5)
assert(min(7, -2, 4) == -2 and max(7, -2, 4) == 7)
assert(min('가', 'A') == 'A' and max('가', 'A') == '가')
assert(not bool(None) and not bool(False) and bool(True))
assert(not bool(0) and bool(-1) and not bool(-0.0) and bool(1.0 / 0.0))
nan: f64 = 0.0 / 0.0
assert(bool(nan))
assert(min(nan, 1.0) != min(nan, 1.0))
assert(max(nan, 1.0) != max(nan, 1.0))
assert(min(1.0, nan) == 1.0 and max(1.0, nan) == 1.0)
assert(1.0 / min(-0.0, 0.0) < 0.0 and 1.0 / max(-0.0, 0.0) < 0.0)
assert(1.0 / abs(-0.0) > 0.0)
assert(bool('\0') and bool('A') and not bool("") and bool("\0"))
assert(ord('A') == 65 and ord("가") == 44032 and dynamic_ord("😀") == 128512)
assert(chr(65) == "A" and chr(0) == "\0" and dynamic_chr(128512) == "😀")
assert(ord(chr(1114111)) == 1114111)
assert(len(chr(44032)) == 1)
check_format()
buffer: Buffer = Buffer(3)
assert(len(buffer) == 3 and bool(buffer))
empty_buffer: Buffer = Buffer(0)
assert(len(empty_buffer) == 0 and not bool(empty_buffer))
values: Array[i32, 5] = [7, -2, 0, 4, 1]
assert(min(values) == -2 and max(values) == 7 and sum(values) == 10)
assert(sum(values, 4) == 14 and sum(values, start=4) == 14)
assert(any(values) and not all(values) and bool(values))
backwards: Slice[i32] = values[::-1]
assert(min(backwards) == -2 and max(backwards) == 7 and sum(backwards) == 10)
assert(subtotal(values[::2]) == 8)
assert(any(backwards) and not all(backwards))
empty: Array[i32, 0] = []
assert(sum(empty) == 0 and sum(empty, 9) == 9)
assert(all(empty) and not any(empty) and not bool(empty))
empty_view: Slice[i32] = values[0:0]
assert(sum(empty_view) == 0 and all(empty_view) and not any(empty_view) and not bool(empty_view))
flags: Array[bool, 3] = [True, False, True]
assert(any(flags) and not all(flags))
glyphs: Array[char, 2] = ['\0', 'A']
assert(all(glyphs) and any(glyphs))
assert(min(glyphs) == '\0' and max(glyphs) == 'A')
floating: Array[f64, 4] = [1.5, -2.0, 0.5, 0.0]
assert(sum(floating) == 0.0 and sum(floating, 2.5) == 2.5)
assert(min(floating) == -2.0 and max(floating) == 1.5 and any(floating) and not all(floating))
assert(min(marker(3), marker(2), marker(1)) == 1)
assert(sum([marker(4), marker(5)], marker(6)) == 15)
'''
    # Generate expectations independently with Python for every existing integer width.
    for integer in ('i8', 'u8', 'i16', 'u16', 'i32', 'u32', 'i64', 'u64'):
        vals = [3, 0, 7, 1] if integer.startswith('u') else [3, -2, 7, 1]
        body += f'v_{integer}: Array[{integer}, 4] = {vals}\n'
        body += f'assert(min(v_{integer}) == {min(vals)} and max(v_{integer}) == {max(vals)})\n'
        body += f'assert(sum(v_{integer}) == {sum(vals)} and sum(v_{integer}[::-2]) == {sum(vals[::-2])})\n'
        body += f'assert(any(v_{integer}) == {any(vals)} and all(v_{integer}) == {all(vals)})\n'
        value = 4 if integer.startswith('u') else -4
        body += f'n_{integer}: {integer} = {value}\nassert(abs(n_{integer}) == 4)\n'
    for integer in ('i8', 'u8', 'i16', 'u16', 'i32', 'u32', 'i64', 'u64', 'isize', 'usize'):
        definitions += f'def format_{integer}() -> None:\n'
        body += f'format_{integer}()\n'
        width = 64 if integer.endswith('size') else int(integer[1:])
        limit = 1 << (width - int(integer.startswith('i')))
        for suffix, n in [('low', -limit if integer.startswith('i') else 0), ('high', limit - 1)]:
            name = f'{integer}_{suffix}'
            definitions += f'    {name}: {integer} = {n}\n'
            for conversion in (str, bin, oct, hex):
                definitions += f'    assert({conversion.__name__}({name}) == "{conversion(n)}")\n'
    body += 'print("builtins passed")\n'
    source.write_text(definitions + 'def main() -> None:\n' + ''.join('    ' + line + '\n' for line in body.splitlines()))
    run(tools, 'tests', source)
    expected = b'3\n2\n1\n4\n5\n6\nbuiltins passed\n'
    for lto in ('off', 'thin'):
        run(compiler, source, '--lto', lto, '-o', binary)
        assert run(binary).stdout == expected
    for mode, artifact in (('--emit-llvm', ir), ('--emit-object', obj)):
        run(compiler, source, mode, '-o', artifact)
        for optimization in ('-O0', '-O3'):
            run(clang, optimization, artifact, runtime, '-licuuc', '-licudata', '-lm', '-o', binary)
            assert run(binary).stdout == expected
    run(clang, '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', ir,
        *sorted((root / 'runtime/src').glob('*.c')), '-I', root / 'runtime/include',
        '-I', root / 'frontend/include', '-licuuc', '-licudata', '-lm', '-o', binary)
    assert run(binary).stdout == expected

    failures = [
        ('def bad(x: i64) -> i64:\n    return abs(x)', 'bad(-9223372036854775808)', 'overflow'),
        ('def bad(x: u64) -> i64:\n    return int(x)', 'bad(18446744073709551615)', 'range'),
        ('def bad(x: f64) -> i64:\n    return int(x)', 'bad(1.0 / 0.0)', 'range'),
        ('def bad(x: f64) -> i64:\n    return int(x)', 'bad(0.0 / 0.0)', 'range'),
        ('def bad(x: i32) -> i32:\n    return sum([x, 1])', 'bad(2147483647)', 'overflow'),
        ('def bad(x: str) -> i64:\n    return ord(x)', 'bad("")', 'Unicode scalar'),
        ('def bad(x: str) -> i64:\n    return ord(x)', 'bad("ab")', 'Unicode scalar'),
        ('def bad(x: i64) -> str:\n    return chr(x)', 'bad(-1)', 'Unicode scalar'),
        ('def bad(x: i64) -> str:\n    return chr(x)', 'bad(55296)', 'Unicode scalar'),
        ('def bad(x: i64) -> str:\n    return chr(x)', 'bad(1114112)', 'Unicode scalar'),
    ]
    for operation in ('min', 'max'):
        failures.append((f'def bad(x: Slice[i32]) -> i32:\n    return {operation}(x)',
                         'bad(values[0:0])', 'non-empty'))
    for index, (declaration, expression, message) in enumerate(failures):
        case = directory / f'bad-{index}.tp'
        case.write_text(declaration + '\n\ndef main() -> None:\n    values: Array[i32, 1] = [1]\n    print(' + expression + ')\n')
        run(compiler, case, '-o', binary)
        run(binary, failure=True, contains=message)

    # An indirect write in a later loop iteration invalidates earlier constant proofs.
    source.write_text("""def main() -> None:
    values: Array[i64, 1] = [1]
    iteration: i64 = 0
    while iteration < 2:
        for index in range(0, 1, sum(values)):
            print(7)
        unsafe:
            pointer: Array[i64, 1]* = &values
            *pointer = [0]
        iteration = iteration + 1
    print(9)
""")
    run(compiler, source, '-o', binary)
    result = run(binary, failure=True, contains='step')
    # The hosted failure path uses _Exit; buffered earlier print output may be lost.
    assert result.stdout in (b'', b'7\n'), result

    source.write_text('@no_alloc\ndef bad(point: i64) -> str:\n    return chr(point)\n')
    run(compiler, source, '--check', failure=True, contains='@no_alloc function may allocate')
    source.write_text('@no_alloc\ndef pure(values: Slice[i32]) -> i32:\n    return sum(values)\n')
    run(compiler, source, '--check')

    for value in ('str(1)', 'str(1.0)', 'bin(42)', 'oct(0)', 'hex(-1)'):
        source.write_text(f'@no_alloc\ndef bad() -> str:\n    return {value}\n')
        run(compiler, source, '--check', failure=True, contains='@no_alloc function may allocate')
    source.write_text('@no_alloc\ndef empty() -> str:\n    return str()\n@no_alloc\ndef none() -> str:\n    return str(None)\n')
    run(compiler, source, '--check')

    # Basic string operations must no longer pull the ICU archive object.
    for text, icu in (("print(chr(44032))", False), ("print(hex(-42))", False), ('print("ABC".lower())', True)):
        source.write_text('def main() -> None:\n    ' + text + '\n')
        run(compiler, source, '-o', binary)
        dependencies = run('readelf', '-d', binary).stdout
        assert (b'libicuuc' in dependencies) == icu, dependencies

    # Actual libc/runtime-free host ELF. This does not claim MCU target support.
    source.write_text('def core_select(a: i64, b: i64) -> i64:\n    return max(min(a, b), 0)\n'
                     'def core_truth(a: f64) -> bool:\n    return bool(a)\n'
                     'def core_ord(a: char) -> i64:\n    return ord(a)\n')
    run(compiler, source, '--emit-object', '-o', obj)
    assert not run('nm', '-u', obj).stdout.strip()
    entry = directory / 'entry.S'
    entry.write_text('.text\n.globl _start\n_start:\n  mov $7, %rdi\n  mov $4, %rsi\n'
                     '  call core_select\n  cmp $4, %rax\n  setne %dil\n  movzbl %dil, %edi\n'
                     '  mov $60, %eax\n  syscall\n.section .note.GNU-stack,"",@progbits\n')
    run(clang, '-nostdlib', '-static', '-no-pie', entry, obj, '-o', binary)
    run(binary)
    assert b'(NEEDED)' not in run('readelf', '-d', binary).stdout

print('Builtins ELF/ThinLTO, LLVM/object O0/O3, sanitizer, errors and dependency checks passed')
