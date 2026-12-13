# Builtin functions

Builtins are available without importing a module. Calls use Python's familiar
`name(arguments)` spelling, with statically checked Taipan types. They do not
require a Python interpreter or a dynamic object runtime. A user function or
struct with the same name retains the existing precedence over a builtin.

[`std.math`](specification.md#math) is an explicit import. For example,
`from std.math import sqrt` makes `sqrt(9)` available and returns an `f64`.
See the [math example](../examples/math.tp). Use `math.isclose(a, b, abs_tol=1e-8)`
for comparisons near zero. Specify tolerances by keyword.

[`std.statistics`](specification.md#statistics) provides `mean`, `median`, `variance`,
`stdev`, `pvariance` and `pstdev` on numeric arrays, slices and vectors. Only
`median` needs a temporary copy. Sample variance and standard deviation need at
least two values. See [statistics.tp](../examples/statistics.tp).

## Numeric and sequence operations

| Call | Accepted values | Result |
| --- | --- | --- |
| `abs(x)` | Integer, `f32`, `f64` | Same type as `x` |
| `min(a, b, ...)`, `max(a, b, ...)` | At least two numbers of one type, or chars | Same type |
| `min(values)`, `max(values)` | Numeric/char `Array`, `Slice` or `Vec` | Element type |
| `sum(values)` | Numeric `Array`, `Slice` or `Vec` | Element type, starting at zero |
| `sum(values, start)` / `sum(values, start=...)` | Same sequence, `start` of its element type | Element type |
| `all(values)`, `any(values)` | Numeric/bool/char `Array`, `Slice` or `Vec` | `bool` |
| `len(value)` | `str`, `Array`, `Slice`, `Vec`, `Buffer` | `i64` |

```taipan
def main() -> None:
    values: Array[i32, 4] = [3, -2, 7, 1]
    print(abs(values[1]))
    print(min(values))
    print(max(3, 8, 2))
    print(sum(values[::-1], 10))
    print(all(values))
    print(any(values))
```

Existing contextual literal typing applies; concrete numeric types are not
silently mixed. Integer `abs` and each addition in `sum` obey checked overflow in
every build. Known invalid constant expressions are diagnosed during compilation;
other failures use the current runtime error path. The signed minimum has no
representable positive absolute value in its own type.

Empty `sum` returns its start value (zero by default), `all` returns `True`, and
`any` returns `False`. Empty `min`/`max` is an error. A typed empty array retains
its element type; an untyped empty literal uses `i64` for numeric reductions.
`all`/`any` stop inspecting elements once the result is decided. Constructing
their input array still evaluates its elements normally before the call.

Reductions traverse the sequence in order, including reversed/strided slices.
Floating `sum` uses ordinary sequential IEEE addition; it does not implement
Python's compensated summation algorithm. `min`/`max` retain the first value on
ties and use ordered floating comparisons, including when a NaN is encountered.
`abs(-0.0)` produces positive zero.

This implementation supports these concrete containers, not a general iterable
protocol. String/Buffer reductions, generators, `key` callbacks, `default` for
empty extrema and heterogeneous comparisons are not implemented.

## Explicit conversions and characters

| Call | Accepted values | Result |
| --- | --- | --- |
| `str()`, `str(x)` | No value, number, bool, char, str or `None` | Empty string or text representation |
| `bin(n)`, `oct(n)`, `hex(n)` | Integer | Lowercase text with base prefix, e.g. `"-0x2a"` |
| `bool()` | No argument | `False` |
| `bool(x)` | Number, bool, char, `None`, str, Array, Slice, Vec, Buffer | Truth value |
| `int()` | No argument | `i64` zero |
| `int(x)` | Number, bool, char, str | Checked `i64` conversion |
| `int(text, base)` / `int(text, base=...)` | str and integer radix | Checked `i64` parsing |
| `float()` | No argument | `f64` zero |
| `float(x)` | Number, bool, str | `f64` conversion |
| `ord(x)` | char or exactly one Unicode scalar in str | Scalar value as `i64` |
| `chr(x)` | Integer Unicode scalar | One-scalar `str` |

```taipan
def main() -> None:
    print(hex(-42))
    print("port " + str(8080))
    print(int(3.75))
    print(float(3))
    print(bool("Taipan"))
    print(ord("가"))
    print(chr(44032))
```

`int` and `float` are call names, not new type spellings. Explicit declarations
continue to use `i64`, `f64` and the other existing types. Unlike Python's
arbitrary-precision integer, `int` is a bounded signed 64-bit conversion. Float
to integer truncates toward zero; NaN, infinity and out-of-range results fail.
String conversion of a number or character allocates. An existing string keeps
its original value and lifetime. Empty, `None` and boolean conversions select
static strings. Floats use the native print precision (9 or 17 significant
digits) in the C numeric locale, so `str(1.0)` returns `"1"`. The sign precedes
the prefix in `bin`, `oct` and `hex`.

User-defined conversion hooks are not implemented. Existing `i8`…`u64`, `f32`, `f64`, `char` and `str(char)` conversions
retain their previous behavior.

Zero numbers, `False`, `None` and empty strings/containers are false. NaN is true.
A `char` is one character and is always true, including `'\0'`; `"\0"` is also
a nonempty string. These explicit conversions do not relax the existing bool
requirements on conditions or logical operators.

`chr` returns a string, while `char` returns Taipan's separate scalar character
type. The valid range is 0 through 1114111, excluding surrogate code points
55296–57343. Rejecting surrogates preserves Taipan's valid UTF-8 string model;
Python can represent isolated surrogates, so this is an intentional difference.
NUL is allowed and remains length-delimited. `ord` counts Unicode scalars, not
bytes or grapheme clusters; an empty or multi-scalar string fails.

## Splitting, joining and searching strings

[Example](../examples/strings.tp) and [native tests](../tests/native-string-methods.py).

- `split(sep=None, maxsplit=-1)` and `rsplit` return a `Vec[str]`. With an
  explicit separator, consecutive matches preserve empty fields. With no
  separator, runs of Unicode whitespace separate words. Right splitting
  chooses matches from the end and preserves the order of the fields.
- `splitlines(keepends=False)` recognizes Unicode line boundaries and CRLF.
- `sep.join(parts)` accepts a `Vec[str]` or a strided `Slice[str]`.
- `rfind(sub, start, stop)` returns the last matching scalar index, or −1.
  Both bounds are optional. The search itself requires no allocation.

## Unicode classification and case folding

Use `text.casefold()` for caseless comparisons such as
`"Straße".casefold() == "STRASSE".casefold()`. The result can change length.

`isalpha`, `isalnum`, `isascii`, `isdecimal`, `isdigit`, `isnumeric`, `isspace`,
`islower`, `isupper`, `istitle` and `isprintable` take no arguments and return
a boolean without constructing a string. Only `isascii` and `isprintable`
are true for an empty string. Numeric categories differ. For example, `"²"`
passes `isdigit` and `isnumeric` but fails `isdecimal`.

## Removing text

Taipan's `s.remove(sub)` returns a new string with every non-overlapping match
removed, just like `s.replace(sub, "")`. An empty pattern leaves the contents
unchanged. Use `replace(sub, "", 1)` for the first match anywhere. The former
`removeprefix` and `removesuffix` methods have been retired. For one boundary
match, check `startswith` or `endswith` and slice the string. Guard an empty
suffix before using `s[:-len(suffix)]` because `-0` is zero.

## Parsing numeric strings

`int("42")` parses decimal text. An explicit base may be 2 through 36, or zero
for Python-style `0b`/`0o`/`0x` prefix detection. Base zero rejects nonzero values
with an unprefixed leading zero; decimal default parsing still accepts `"0012"`.
Base letters are ASCII and case-insensitive. A single underscore may separate
digits, and may follow an accepted radix prefix (`int("0x_ff", 0)`). Signs and
surrounding whitespace are allowed, but embedded whitespace is not.

`float("1_234.5e-2")` parses decimal significands and optional exponents.
Case-insensitive `inf`, `infinity` and `nan`, with an optional sign, are accepted.
Underscores must be between digits. Hexadecimal floats and NaN payload strings
are not accepted. Overflow yields infinity and underflow follows IEEE rounding,
including signed zero and subnormals. Conversion consumes the complete string;
empty input, malformed separators and embedded NUL are errors.

Both parsers accept Unicode 16.0 decimal (`Nd`) digits and numeric whitespace.
A small shared table and UTF-8 decoder avoid an ICU dependency. Frontend and
runtime share the grammar and bounded integer parser. Invalid constant input is
a compile diagnostic; invalid dynamic input exits with a source byte offset.
Integer parsing checks the signed 64-bit bounds even though Python integers can
grow arbitrarily large.

Integer parsing requires no heap allocation. Hosted float parsing normalizes a
short input into a 128-byte stack buffer; larger inputs use temporary allocated
storage that is freed before returning. `strtod_l` with a per-call C numeric
locale provides rounding without depending on the process locale. Float text
parsing is conservatively an allocation effect and is rejected by `@no_alloc`.
Numeric `float(number)` remains allocation-free. Integer and float parsing are
separate runtime archive objects, so integer parsing does not pull in `strtod`
or its temporary storage path. A freestanding float parser/provider remains a
separate target integration requirement.

## Runtime and compiler boundaries

Free-function builtin checking and return-type inference live in
`frontend/src/semantic/builtins.cpp`. Names and IDs remain in the semantic symbol
model. TIR continues to use `TirBuiltinCall`; no additional IR was introduced.
`backend/src/backend/llvm/builtins.hpp` lowers scalar operations and reductions
with an explicit ID dispatch, independent of enum ordering. The frontend remains
usable without LLVM.

Numeric selection, truth tests and reductions allocate no storage on the heap.
Arrays may need stack backing for iteration. Checked integer operations and
empty extrema retain failure-path support; current hosted error helpers use
libc. Unicode validation/decoding uses the existing small UTF-8 helpers.
`chr` constructs an owned string and therefore allocates; `@no_alloc` rejects it,
as well as the temporary storage potentially needed by `float(str)`.
Its temporary and returned strings use the existing inferred RAII cleanup.

Basic string operations and ICU-dependent strip/case conversion occupy separate
runtime archive objects. The latter is selected when those Unicode operations
are used. The executable driver remains a hosted native ELF linker; neither
this split nor matching Python's call spelling establishes general freestanding
support. See [runtime-and-tasks.md](runtime-and-tasks.md) for the proposed target,
Task and async execution boundaries.

The existing `print`/`Print`, `assert`, `range` and `Buffer` calls remain available.
`print` still takes one value, and `range` remains a for-loop iterable. This
expansion does not claim support for all Python builtins, dynamic reflection,
`eval`/`exec`, file APIs or Python's object protocols.

Reference: [Python builtin functions](https://docs.python.org/3/library/functions.html).
