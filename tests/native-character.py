"""Verify Unicode char values through frontend tools, ELF, LLVM and the runtime."""
from pathlib import Path
import resource
import subprocess
import sys
import tempfile

compiler, tools, hiss, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains.encode() in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="char space ", dir=work) as temporary:
    directory = Path(temporary)
    (directory / "native.h").write_text('static inline char echo_byte(char x) { return x; }\n')
    definitions = '''import c "native.h" as c

@no_alloc
def scalar(number: u64) -> char:
    return char(number)

@no_alloc
def from_text(text: str) -> char:
    return char(text)

@no_alloc
def codepoint(value: char) -> u32:
    return u32(value)

def identity[T](value: T) -> T:
    return value

proto Readable:
    def get(self) -> char

@follows(Readable)
struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value
    def set(self, value: T) -> None:
        self.value = value

enum Glyph:
    Character(value: char)

'''
    body = r'''letter: auto = identity('가')
assert(letter == char(44032))
assert(codepoint(letter) == 44032)
assert(char('A') == 'A')
assert(char("😀") == '😀')
assert(from_text("가") == letter)
assert(str(letter) == "가")
assert(len(str('😀')) == 1)
assert("가A"[0] == "가")
assert(char("가A"[1]) == 'A')
assert('A' < '가' and '😀' > '가')
assert('A' <= 'A' and '가' >= 'A' and 'A' != 'B')
assert('\0' == char(0))
assert('\n' == char(10) and '\t' == char(9) and '\r' == char(13))
assert('\'' == char(39) and '\\' == char(92) and '\"' == char(34))
box: Box[char] = Box[char](letter)
saved: auto = box
box.set('A')
assert(box.get() == 'A' and saved.get() == '가')
letters: Array[char, 3] = ['A', '가', '😀']
previous: auto = letters
letters[0] = '#'
view: Slice[char] = letters[:]
assert(view[0] == '#' and view[-1] == '😀' and previous[0] == 'A')
optional: Optional[char] = letter
if optional is not None:
    assert(optional == '가')
optional = None
assert(optional is None)
glyph: Glyph = Glyph.Character(letter)
match glyph:
    case Glyph.Character(value):
        assert(value == '가')
unsafe:
    p: char* = &letter
    *p = '😀'
    assert(*p == '😀')
    assert(c.echo_byte(65) == 65)
assert(letter == '😀')
print('A')
print('가')
print('😀')
print('\0')
print(str('가'))
print(codepoint('가'))
'''
    for value in (0, 127, 128, 2047, 2048, 55295, 57344, 65535, 65536, 1114111):
        body += f'assert(codepoint(scalar({value})) == {value})\n'
        body += f'assert(from_text(str(scalar({value}))) == scalar({value}))\n'
    for name in ('i8', 'u8', 'i16', 'u16', 'i32', 'u32', 'i64', 'u64'):
        definitions += f'\n@no_alloc\ndef from_{name}(value: {name}) -> char:\n    return char(value)\n'
        definitions += f'\n@no_alloc\ndef to_{name}(value: char) -> {name}:\n    return {name}(value)\n'
        body += f'assert(from_{name}(65) == \'A\')\nassert(to_{name}(\'A\') == 65)\n'
    source = directory / "main.tp"
    source.write_text(definitions + '\ndef main() -> None:\n' + ''.join('    ' + line + '\n' for line in body.splitlines()))
    expected = 'A\n가\n😀\n\0\n가\n44032\n'.encode()
    binary = directory / "program"
    run(compiler, source, '-o', binary)
    assert binary.read_bytes().startswith(b'\x7fELF')
    assert run(binary).stdout == expected
    ir = directory / "main.ll"
    for mode, artifact in (('--emit-llvm', ir), ('--emit-object', directory / 'main.o')):
        run(compiler, source, mode, '-o', artifact)
        for optimization in ('-O0', '-O3'):
            run(clang, optimization, artifact, runtime, '-licuuc', '-licudata', '-o', binary)
            assert run(binary).stdout == expected
    run(clang, '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', ir,
        *sorted((root / 'runtime/src').glob('*.c')), '-I', root / 'runtime/include', '-I', root / 'frontend/include',
        '-licuuc', '-licudata', '-o', binary)
    assert run(binary).stdout == expected

    failures = [
        ('def bad(value: i64) -> char:\n    return char(value)', 'bad(-1)', 'Unicode scalar'),
        ('def bad(value: u64) -> char:\n    return char(value)', 'bad(18446744073709551615)', 'Unicode scalar'),
        ('def bad(value: str) -> char:\n    return char(value)', 'bad("")', 'Unicode scalar'),
        ('def bad(value: str) -> char:\n    return char(value)', 'bad("ab")', 'Unicode scalar'),
        ('def bad(value: str) -> char:\n    return char(value)', 'bad("é")', 'Unicode scalar'),
        ('def bad(value: char) -> i8:\n    return i8(value)', "bad('가')", 'conversion result is out of range'),
        ('def bad(value: char) -> u8:\n    return u8(value)', "bad('가')", 'conversion result is out of range'),
    ]
    for value in (55296, 57343, 1114112):
        failures.append(('def bad(value: u32) -> char:\n    return char(value)', f'bad({value})', 'Unicode scalar'))
    for index, (declaration, expression, message) in enumerate(failures):
        case = directory / f'bad-{index}.tp'
        case.write_text(declaration + '\n\ndef main() -> None:\n    print(' + expression + ')\n')
        run(compiler, case, '-o', binary)
        result = run(binary, failure=True, contains=message)
        assert b'source byte' in result.stderr
        run(compiler, case, '--emit-llvm', '-o', ir)
        run(clang, '-O3', ir, runtime, '-licuuc', '-licudata', '-o', binary)
        run(binary, failure=True, contains=message)

    noalloc = directory / 'noalloc.tp'
    noalloc.write_text("@no_alloc\ndef bad(value: char) -> str:\n    return str(value)\n")
    run(compiler, noalloc, '--emit-llvm', '-o', ir, failure=True, contains='no_alloc')
    run(hiss, 'check', source, '--compiler', compiler, '--tools', tools)
    tests = directory / 'character-test.tp'
    tests.write_text("@test\ndef unicode() -> None:\n    assert(str(char(44032)) == \"가\")\n")
    run(hiss, 'test', tests, '--compiler', compiler, '--tools', tools, contains='1 passed')
    run(hiss, 'build', source, '--compiler', compiler, '--tools', tools, '-o', binary, contains='BUILD')
    run(hiss, 'build', source, '--compiler', compiler, '--tools', tools, '-o', binary, contains='FRESH')
    assert run(binary).stdout == expected
    print('char ELF/object/LLVM, O0/O3, sanitizers, Hiss and checked failures passed')
