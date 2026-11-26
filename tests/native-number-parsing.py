"""Integer/float text parsing: independent Python differential and native pipeline."""
from pathlib import Path
import ctypes
import json
import math
import os
import random
import resource
import struct
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1"})
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains.encode() in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


def quoted(value):
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"').replace('\0', '\\0').replace('\n', '\\n').replace('\r', '\\r').replace('\t', '\\t') + '"'


with tempfile.TemporaryDirectory(prefix="numeric parsing ", dir=work) as temporary:
    directory = Path(temporary)
    wrapper = directory / 'lexical.c'
    wrapper.write_text('''#include "taipan/support/numeric_parse.h"
int parse_int(const char *s, size_t n, int64_t base, int64_t *out) { return taipan_parse_integer_text(s,n,base,out); }
int valid_float(const char *s, size_t n) { size_t length; return taipan_parse_float_text(s,n,0,&length); }
''')
    shared = directory / 'parsing.so'
    run(clang, '-shared', '-fPIC', '-O2', wrapper, root / 'runtime/src/parse_float.c',
        '-I', root / 'frontend/include', '-I', root / 'runtime/include', '-o', shared)
    api = ctypes.CDLL(str(shared))
    api.parse_int.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int64, ctypes.POINTER(ctypes.c_int64)]
    api.valid_float.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    parse_float = api.__taipan_parse_float
    parse_float.argtypes = [ctypes.c_char_p, ctypes.c_int64, ctypes.c_uint64]
    parse_float.restype = ctypes.c_double
    integer_cases = [(text, base) for text in ('', ' ', '+', '-', '0', '00', '01', '0_0', '0_1', '1__2', '_1', '1_',
        '0x_ff', '0xff', '0b_101', '0o_77', '0x', '0x__1', '0b2', '1 2', '12\0', '1.0', '1e2', '\x1c1',
        '\x851', '\u200312\u3000', '٠١٢', '１２３', '٠x10', '-9223372036854775808', '9223372036854775808',
        '-9223372036854775809', 'z', 'Z', '9'*500) for base in (0, 2, 8, 10, 16, 36, -1, 1, 37)]
    rng = random.Random(7041)
    digits = '0123456789abcdefghijklmnopqrstuvwxyz'
    for unused in range(2500):
        base = rng.randrange(2, 37)
        number = rng.randrange(-(1 << 63), 1 << 63)
        magnitude = abs(number)
        text = ''
        while magnitude:
            text = digits[magnitude % base] + text
            magnitude //= base
        text = text or '0'
        if rng.randrange(2): text = '_'.join(text)
        if number < 0: text = '-' + text
        elif rng.randrange(2): text = '+' + text
        integer_cases.append((' \t' + text + '\n', base))
    for text, base in integer_cases:
        encoded = text.encode()
        result = ctypes.c_int64()
        status = api.parse_int(encoded, len(encoded), base, ctypes.byref(result))
        try:
            expected = int(text, base)
            valid = -(1 << 63) <= expected < (1 << 63)
        except ValueError:
            valid = False
        assert (status == 0) == valid, (text, base, status)
        if valid: assert result.value == expected, (text, base, result.value, expected)
    float_cases = ['', ' ', '+', '-', '.', '1.', '.5', '1.e2', '+1_234.5_6e-2', '1__2', '1_.0', '1._0',
        '1e+_2', '1e2_', '1e', '1e+', 'nan(1)', 'nan', '-NaN', '+Infinity', '-inf', 'InfinitY',
        '0x1p2', '1\0', '\x1c1', '\x851', '\u20031.5\u3000', '١.٥', '１２.５', '-0', '-0.0',
        '1e999', '-1e-999', '2.2250738585072014e-308', '4.9406564584124654e-324', '2.4703282292062327e-324',
        '1.7976931348623157e308', '1.7976931348623159e308', '0.' + '0'*500 + '1', '1'*500]
    for unused in range(2500):
        number = rng.getrandbits(53)
        text = ('-' if rng.randrange(2) else '+') + str(number) + 'e' + str(rng.randrange(-350, 350))
        float_cases.append(text)
    for text in float_cases:
        encoded = text.encode()
        status = api.valid_float(encoded, len(encoded))
        try:
            expected = float(text)
            valid = True
        except ValueError:
            valid = False
        assert (status == 0) == valid, (text, status)
        if valid:
            actual = parse_float(encoded, len(encoded), 0)
            assert math.isnan(actual) if math.isnan(expected) else struct.pack('d', actual) == struct.pack('d', expected), (text, actual, expected)

    source, binary, ir, obj = [directory / name for name in ('main.tp', 'program', 'main.ll', 'main.o')]
    definitions = '''@no_alloc
def integer(text: str, base: i64) -> i64:
    return int(text, base=base)

def decimal(text: str) -> f64:
    return float(text)

'''
    body = ['assert(integer(" -9_223_372_036_854_775_808 ", 10) == -9223372036854775808)',
            'assert(integer("0x_ff", 0) == 255)', 'assert(integer("zz", 36) == 1295)',
            'assert(int("１２３") == 123 and integer("١٢٣", 10) == 123)',
            'assert(int("0o77", base=8) == 63)',
            'assert(decimal(" +1_2.5e-1 ") == 1.25 and float("١.٥") == 1.5)',
            'assert(decimal("inf") == 1.0 / 0.0 and decimal("-Infinity") < 0.0)',
            'assert(decimal("nan") != decimal("nan"))',
            'assert(1.0 / decimal("-0.0") < 0.0)',
            'assert(decimal("1e999") == 1.0 / 0.0 and decimal("1e-999") == 0.0)',
            'assert(integer("1" * 1, 10) == 1)',
            'assert(decimal(' + quoted('0.' + '0'*500 + '1') + ') == 0.0)',
            'print("numeric parsing passed")']
    source.write_text(definitions + 'def main() -> None:\n' + ''.join('    '+line+'\n' for line in body))
    expected = b'numeric parsing passed\n'
    for lto in ('off', 'thin'):
        run(compiler, source, '--lto', lto, '-o', binary)
        assert run(binary).stdout == expected
    for mode, artifact in (('--emit-llvm', ir), ('--emit-object', obj)):
        run(compiler, source, mode, '-o', artifact)
        for opt in ('-O0', '-O3'):
            run(clang, opt, artifact, runtime, '-licuuc', '-licudata', '-lm', '-o', binary)
            assert run(binary).stdout == expected
    run(clang, '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', ir,
        *sorted((root / 'runtime/src').glob('*.c')), '-I', root / 'runtime/include',
        '-I', root / 'frontend/include', '-licuuc', '-licudata', '-lm', '-o', binary)
    assert run(binary).stdout == expected
    for index, (expression, message) in enumerate([
        ('integer("12a",10)', 'invalid numeric string'), ('integer("1\\0",10)', 'invalid numeric string'),
        ('integer("9223372036854775808",10)', 'i64 range'), ('integer("1",1)', 'base must'),
        ('integer("01",0)', 'invalid numeric string'), ('decimal("1e+")', 'invalid numeric string'),
        ('decimal("nan(1)")', 'invalid numeric string'), ('decimal("1\\0")', 'invalid numeric string')]):
        source.write_text(definitions + 'def main() -> None:\n    print('+expression+')\n')
        run(compiler, source, '-o', binary)
        run(binary, failure=True, contains=message)
    source.write_text('@no_alloc\ndef bad(text: str) -> f64:\n    return float(text)\n')
    run(compiler, source, '--check', failure=True, contains='@no_alloc')
    # Locale state belongs to foreign code too; decimal interpretation stays C-locale.
    source.write_text(definitions + 'def main() -> None:\n    print(integer("42",10))\n')
    run(compiler, source, '-o', binary)
    dependencies = run('readelf', '-d', binary).stdout
    assert b'libicu' not in dependencies

print('Numeric parsing differential cases:', len(integer_cases), 'integers and', len(float_cases), 'floats; native/sanitizer checks passed')
