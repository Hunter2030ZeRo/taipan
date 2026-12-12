"""Exercise every integer width through LLVM, object and embedded ELF output."""
from pathlib import Path
import resource
import subprocess
import sys
import tempfile

compiler, clang, runtime, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
types = [(f"{prefix}{width}", width, prefix == "i") for width in (8, 16, 32, 64) for prefix in ("i", "u")]
types += [("isize", 64, True), ("usize", 64, False)]


def run(*args, success=True, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=60)
    assert (result.returncode == 0) == success, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="numeric space ", dir=work) as temporary:
    directory = Path(temporary)
    header = directory / "native.h"
    header.write_text('#include <stdint.h>\n#include <stddef.h>\n#define WIDE_MAX 18446744073709551615ULL\n#define NEG_UNSIGNED (-1U)\nenum Wide { WIDE_ENUM = 18446744073709551615ULL };\n'
                      'static inline size_t size_value(size_t value) { return value; }\n'
                      + ''.join(f'static inline {"int" if sign else "uint"}{width}_t native_{name}({"int" if sign else "uint"}{width}_t value) {{ return value; }}\n' for name, width, sign in types))
    native = directory / "native.c"
    native.write_text('#include <stdint.h>\n' + ''.join(f'{"int" if sign else "uint"}{width}_t manual_{name}({"int" if sign else "uint"}{width}_t value) {{ return value; }}\n' for name, width, sign in types))
    native_object = directory / "native.o"
    run(clang, "-fPIC", "-c", native, "-o", native_object)
    declarations = ['import c "native.h" as c', 'def identity[T](x: T) -> T:\n    return x', 'struct Box[T]:\n    value: T']
    body = []
    for name, width, sign in types:
        low, high = (-(1 << (width - 1)), (1 << (width - 1)) - 1) if sign else (0, (1 << width) - 1)
        declarations += [f'@extern("C")\ndef manual_{name}(x: {name}) -> {name}',
                         f'@no_alloc\ndef add_{name}(a: {name}, b: {name}) -> {name}:\n    return a + b',
                         f'@no_alloc\ndef floor_{name}(a: {name}, b: {name}) -> {name}:\n    return a // b',
                         f'@no_alloc\ndef cast_{name}(a: f64) -> {name}:\n    return {name}(a)']
        body += [f'assert(add_{name}({high - 1}, 1) == {high})',
                 f'assert(floor_{name}({high}, 2) == {high // 2})',
                 f'assert(identity[{name}]({high}) == {high})',
                 f'box_{name}: Box[{name}] = Box[{name}]({low})',
                 f'assert(box_{name}.value == {low})',
                 f'assert(cast_{name}(3.9) == 3)',
                 f'assert(({name}(1) << {width - 1}) == {low if sign else 1 << (width - 1)})',
                 f'assert(({name}({high}) >> {width - 1}) == {0 if sign else 1})']
        body += ['unsafe:', f'    assert(c.native_{name}({low}) == {low})', f'    assert(c.native_{name}({high}) == {high})',
                 f'    assert(manual_{name}({low}) == {low})', f'    assert(manual_{name}({high}) == {high})']
        for target, target_width, target_signed in types:
            declarations += [f'@no_alloc\ndef convert_{name}_{target}(a: {name}) -> {target}:\n    return {target}(a)']
            body += [f'assert(convert_{name}_{target}(1) == 1)']
            target_low, target_high = (-(1 << (target_width - 1)), (1 << (target_width - 1)) - 1) if target_signed else (0, (1 << target_width) - 1)
            for value in {max(low, target_low), min(high, target_high)}:
                body += [f'assert(convert_{name}_{target}({value}) == {value})']
    body += ['assert(u64(18446744073709551615) / u64(3) == 6148914691236517205.0)',
             'assert(u64(1) / u64(18446744073709551615) == 5.421010862427522e-20)',
             'assert(u64(18446744073709551615) // u64(3) == 6148914691236517205)',
             'assert(u64(18446744073709551615) % u64(3) == 0)',
             'assert(u64(-0.9) == 0)', 'assert(i8(-128.9) == -128)',
             'x: i8 = 127', 'saved: auto = x', 'unsafe:', '    p: i8* = &x', '    *p = 0',
             'assert(x + 1 == 1)', 'assert(saved == 127)',
             'unsafe:', '    size: c.size_t = c.size_value(18446744073709551615)',
             '    assert(size == u64(18446744073709551615))',
             '    assert(u64(c.WIDE_MAX) == u64(18446744073709551615))',
             '    assert(u64(c.WIDE_ENUM) == u64(18446744073709551615))',
             '    assert(u32(c.NEG_UNSIGNED) == u32(4294967295))']
    for name, width, sign in types:
        start = (1 << (width - (1 if sign else 0))) - 3
        stop = start + 2
        body += [f'count_{name}: i64 = 0', f'for item_{name} in range({name}({start}), {name}({stop}), {name}(3)):',
                 f'    count_{name} = count_{name} + 1', f'assert(count_{name} == 1)']
        if sign:
            low = -(1 << (width - 1))
            body += [f'for down_{name} in range({name}({low + 1}), {name}({low}), {name}(-2)):',
                     f'    assert(down_{name} == {low + 1})']
    body += ['data: Array[isize, 3] = [-4, -3, 7]', 'n: usize = usize(len(data))',
             'data[n - 1] = 9', 'assert(data[isize(-1)] == 9)',
             'view: Slice[isize] = data[:]', 'assert(view[usize(1)] == -3)',
             'assert(sum(view) == 2)', 'assert(min(view) == -4)', 'assert(abs(data[0]) == 4)',
             'print(usize(18446744073709551615))', 'print(isize(-9223372036854775808))',
             'print(u64(18446744073709551615))', 'print(i8(-128))', 'print("integer types passed")']
    source = directory / "main.tp"
    source.write_text('\n\n'.join(declarations) + '\n\ndef main() -> None:\n' + ''.join('    ' + line + '\n' for line in body))
    binary = directory / "program"
    run(compiler, source, "--link-object", native_object, "-o", binary)
    expected = '18446744073709551615\n-9223372036854775808\n18446744073709551615\n-128\ninteger types passed\n'
    assert run(binary).stdout == expected
    for mode, suffix in (("--emit-llvm", ".ll"), ("--emit-object", ".o")):
        artifact = directory / ("module" + suffix)
        run(compiler, source, mode, "-o", artifact)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, native_object, runtime, "-licuuc", "-licudata", "-o", binary)
            assert run(binary).stdout == expected

    failures = []
    for name, width, sign in types:
        low, high = (-(1 << (width - 1)), (1 << (width - 1)) - 1) if sign else (0, (1 << width) - 1)
        for op, a, b in (("+", high, 1), ("-", low, 1), ("*", high, 2)):
            failures.append((f'def bad(a: {name}, b: {name}) -> {name}:\n    return a {op} b', f'bad({a}, {b})', 'overflow'))
        failures.append((f'def bad(a: {name}) -> {name}:\n    return -a', f'bad({low if sign else 1})', 'overflow'))
        failures.append((f'def bad(a: {name}, b: {name}) -> {name}:\n    return a // b', 'bad(1, 0)', 'division or modulo by zero'))
        failures.append((f'def bad(a: u64) -> {name}:\n    return {name}(1) << a', f'bad({width})', 'shift count'))
        if sign:
            failures.append((f'def bad(a: {name}, b: {name}) -> {name}:\n    return a // b', f'bad({low}, -1)', 'out of range'))
    for conversion, argument in (("u8", "256.0"), ("u64", "18446744073709551616.0"), ("i64", "9223372036854775808.0"),
                                 ("i16", "0.0 / 0.0"), ("u32", "1.0 / 0.0"), ("u8", "-1.0")):
        failures.append((f'def bad(a: f64) -> {conversion}:\n    return {conversion}(a)', f'bad({argument})', 'conversion result is out of range'))
    failures += [('def bad(a: u64) -> i64:\n    return i64(a)', 'bad(18446744073709551615)', 'conversion result is out of range'),
                 ('def bad(a: i64) -> u64:\n    return u64(a)', 'bad(-1)', 'conversion result is out of range')]
    for name, width, sign in types:
        low, high = (-(1 << (width - 1)), (1 << (width - 1)) - 1) if sign else (0, (1 << width) - 1)
        for target, target_width, target_signed in types:
            target_low, target_high = (-(1 << (target_width - 1)), (1 << (target_width - 1)) - 1) if target_signed else (0, (1 << target_width) - 1)
            for value in {low, high}:
                if not target_low <= value <= target_high:
                    failures.append((f'def bad(a: {name}) -> {target}:\n    return {target}(a)', f'bad({value})', 'conversion result is out of range'))
    for index, (declaration, expression, message) in enumerate(failures):
        case = directory / f'bad-{index}.tp'
        case.write_text(declaration + '\n\ndef main() -> None:\n    print(' + expression + ')\n')
        run(compiler, case, '-o', binary)
        run(binary, success=False, contains=message)
    # An optimized external LLVM build must retain dynamic checks too.
    ir = directory / 'failure.ll'
    run(compiler, case, '--emit-llvm', '-o', ir)
    run(clang, '-O3', ir, runtime, '-licuuc', '-licudata', '-o', binary)
    run(binary, success=False, contains='conversion result is out of range')
    print(f'all integer widths, casts, FFI, range limits, O0/O3 and {len(failures)} dynamic failures passed')
