# Unicode characters

`char` stores one Unicode scalar value in 32 bits. Single quotes produce `char`;
double quotes continue to produce `str`. A scalar is not necessarily a complete
user-perceived character: a letter followed by a combining mark contains two
scalars, and therefore cannot be one `char` literal.

```taipan
letter: char = '가'
emoji: auto = '😀'
newline: char = '\n'
print(letter)
text: str = str(letter)
point: u32 = u32(letter)
assert(char(44032) == letter)
assert(char("가") == letter)
```

See the complete [runnable example](../examples/characters.tp).

Character literals accept `\0`, `\'`, `\"`, `\\`, `\n`, `\r`, and `\t`.
Literal decoding requires exactly one scalar, including for NUL. Empty literals,
multiple scalars, malformed UTF-8 and unknown escapes are diagnosed. Unicode
escape notation has not been added.

`char(integer)` accepts any supported signed or unsigned integer type, with
checks for the scalar range U+0000 through U+10FFFF, excluding U+D800 through
U+DFFF. `char(str)` requires exactly one scalar after UTF-8 decoding. `char(char)`
is an identity conversion. Invalid constants are diagnosed during compilation;
dynamic failures print a runtime diagnostic with the source byte offset and exit
with status 1. Constant validation follows the existing limited constant checker,
not arbitrary evaluation of function bodies.

Explicit integer constructors such as `u32(letter)` return the scalar's numeric
value. Narrow targets use the existing checked conversion rules. There are no
implicit conversions between char, integers and strings, and no char arithmetic.
Char comparisons use Unicode scalar order. `str(char)` produces a UTF-8 string
with the existing compiler-managed lifetime; it allocates and is rejected inside
`@no_alloc`. Character conversion and integer extraction do not allocate. Print
uses the existing single runtime print entry point, including for embedded NUL.

Chars work as parameters/results, inferred locals, fields, generic arguments,
enum payloads, Optional values and Array/Slice elements. Existing snapshot and
mutability inference applies. String indexing still returns a one-scalar `str`;
use `char(text[index])` when a char is required. Strings remain immutable.

C/C++ `char`, `signed char` and `unsigned char` retain their existing Clang-derived
8-bit integer mappings. Taipan char is distinct; direct char values in external
function signatures are rejected. Raw `char*` points to 32-bit Taipan scalars,
not C string bytes. As with other unsafe pointer operations, the binding author
must ensure correct layout, valid values and lifetimes.

`frontend_character_pipeline` covers syntax, inference, diagnostics and formatting.
`native_character_pipeline` covers ELF/object/LLVM output, O0/O3, UTF-8 boundary
values, NUL output, aggregate/generic use, C byte-char compatibility, checked
runtime failures, allocation effects, Hiss and ASan/UBSan. The standalone frontend
consumer also checks char support without LLVM. The VS Code grammar recognizes
single-quoted literals and their escapes.
