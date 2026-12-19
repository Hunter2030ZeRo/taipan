"""Verify composed resource lifetimes, snapshots, receivers and inferred returns."""
from pathlib import Path
import json
import os
import re
import resource
import subprocess
import sys
import tempfile

compiler, tools, hiss, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:]]
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(*args, failure=False, contains=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    assert (result.returncode != 0) == failure, (args, result.returncode, result.stdout, result.stderr)
    if contains is not None:
        assert contains in result.stdout + result.stderr, (args, contains, result.stdout, result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="aggregate space ", dir=work) as temporary:
    directory = Path(temporary)
    fixture = root / "examples/resources"
    for name in ("binding.tp", "native.h"):
        (directory / name).write_bytes((fixture / name).read_bytes())
    definitions = '''from binding import NativeBuffer, create as create_native

struct Record:
    name: str
    data: Buffer
    native: NativeBuffer
    def rename(self, name: str) -> None:
        self.name = name
    @no_alloc
    def buffer(self) -> Buffer:
        return self.data
    @no_alloc
    def handle(self) -> NativeBuffer:
        return self.native
    def replace(self) -> Buffer:
        self.data = Buffer(2)
        return self.data
    def replace_native(self) -> NativeBuffer:
        self.native = create_native(91)
        return self.native

struct Outer:
    record: Record
    other: Buffer
    def replace_nested(self) -> Buffer:
        return self.record.replace()
    def rename_nested(self, name: str) -> None:
        self.record.rename(name)

struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value

def make(value: i32) -> Record:
    return Record("record".upper(), Buffer(2), create_native(value))

def touch(value: Record) -> None:
    value.data.write(0, 3)

def native_read(value: Record) -> i32:
    return value.native.read()

def relay(value: Record, count: i32) -> Record:
    if count == 0:
        return value
    return relay(value, count - 1)

def scope() -> None:
    current: auto = make(7)
    metadata: auto = current
    touch(current)
    assert(native_read(metadata) == 7)
    saved: auto = current
    current.rename("changed".upper())
    assert(saved.name == "RECORD")
    assert(current.name == "CHANGED")
    current.data = Buffer(2)
    current.data.write(0, 9)
    assert(saved.data.read(0) == 3)
    assert(current.data.read(0) == 9)
    boxed: Box[Record] = Box(current)
    observed: auto = relay(boxed.get(), 5)
    assert(observed.name == "CHANGED")
    captured: auto = observed.buffer()
    handle: auto = observed.handle()
    current = make(8)
    assert(captured.read(0) == 9)
    assert(handle.read() == 7)
    outer: auto = Outer(current, Buffer(1))
    original: auto = outer
    outer.rename_nested("outer".upper())
    changed: auto = outer.replace_nested()
    changed.write(0, 17)
    assert(original.record.name == "RECORD")
    assert(original.record.data.read(0) == 0)
    # Other references finish before mutating the shared native field.
    assert(original.record.native.read() == 8)
    outer.record.native.add(1)
    assert(outer.record.native.read() == 9)
    print("scope passed")

def loops() -> None:
    current: auto = make(0)
    for index in range(200):
        saved: auto = current
        current = make(i32(index) + 1)
        current.data.write(0, 7)
        assert(saved.native.read() == i32(index))
        # Both branches hold complete handle snapshots across field updates.
        if index % 2 == 0:
            current.rename("even".upper())
        else:
            current.data = Buffer(2)
    print("loops passed")

def owned_field() -> NativeBuffer:
    local: auto = make(31)
    return local.handle()

struct Leaf:
    data: Buffer
    native: NativeBuffer

struct Pair:
    first: Leaf
    second: Leaf

def choose_pair(value: Leaf, keep: bool) -> Pair:
    if keep:
        return Pair(value, value)
    return Pair(value, Leaf(Buffer(2), create_native(53)))

def handoff(keep: bool) -> None:
    source: auto = Leaf(Buffer(1), create_native(41))
    pair: auto = choose_pair(source, keep)
    source = Leaf(Buffer(3), create_native(67))
    assert(pair.first.data.length() == 1)
    assert(pair.first.native.read() == 41)
    pair.first = source
    assert(pair.first.native.read() == 67)
    if keep:
        assert(pair.second.data.length() == 1)
        assert(pair.second.native.read() == 41)
    else:
        assert(pair.second.data.length() == 2)
        assert(pair.second.native.read() == 53)

struct Label:
    text: str

enum Entry:
    Empty
    Full(record: Record)

def tagged() -> None:
    entry: auto = Entry.Full(make(55))
    match entry:
        case Entry.Empty:
            assert(False)
        case Entry.Full(record):
            saved: Optional[Record] = record
            entry = Entry.Empty
            if saved is not None:
                assert(saved.native.read() == 55)

def labels() -> None:
    maybe: Optional[Label] = Label("label".upper())
    if maybe is not None:
        assert(maybe.text == "LABEL")
    enum_label: Label = Label("again".upper())
    same: auto = enum_label
    enum_label.text = "new".upper()
    assert(same.text == "AGAIN")

@test
def managed_case() -> None:
    value: auto = make(3)
    value.data.write(0, 5)
    assert(value.buffer().read(0) == 5)
'''
    module = directory / "records.tp"
    module.write_text(definitions)
    main = directory / "main.tp"
    main.write_text('''from records import scope, loops, labels, owned_field, handoff, tagged
import c "native.h" as audit
def one() -> None:
    handle: auto = owned_field()
    assert(handle.read() == 31)
def main() -> None:
    handoff(True)
    handoff(False)
    unsafe:
        assert(audit.tp_resource_created() == 5)
        assert(audit.tp_resource_destroyed() == 5)
        assert(audit.tp_resource_live() == 0)
    scope()
    loops()
    labels()
    tagged()
    one()
    unsafe:
        assert(audit.tp_resource_live() == 0)
        assert(audit.tp_resource_created() == audit.tp_resource_destroyed())
    print("aggregate resources passed")
''')
    native_object, binary, ir, obj = [directory / name for name in ("native.o", "program", "module.ll", "module.o")]
    run(clang, "-c", fixture / "native.c", "-o", native_object)
    arguments = ["--link-object", native_object]
    expected = "scope passed\nloops passed\naggregate resources passed\n"
    run(compiler, main, "--check", *arguments)
    report = run(compiler, main, "--explain-memory", *arguments).stdout
    assert "managed struct; field-wise resource cleanup" in report
    assert "resource return field aliases parameter 0 field.1" in report
    pair = re.search(r"(?m)^.*\bchoose_pair: scalar/aggregate.*(?:\n  .*)*", report)
    assert pair, "missing choose_pair report"
    assert "physical Buffer certificate: carriers=" in pair[0], pair[0]
    assert re.search(r"ownership transfer:.*borrowed=[1-9]\d*.*fresh=[1-9]\d*", pair[0]), pair[0]
    run(compiler, main, "-o", binary, *arguments)
    assert run(binary).stdout == expected
    for mode, artifact in (("--emit-llvm", ir), ("--emit-object", obj)):
        run(compiler, main, mode, "-o", artifact, *arguments)
        for optimization in ("-O0", "-O3"):
            run(clang, optimization, artifact, native_object, runtime, "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
            assert run(binary).stdout == expected
    instrumented = directory / "native-sanitized.o"
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-c", fixture / "native.c", "-o", instrumented)
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir, instrumented,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
        "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
    assert run(binary).stdout == expected
    run(hiss, "check", main, "--compiler", compiler, "--tools", tools, *arguments)
    run(hiss, "test", module, "--compiler", compiler, "--tools", tools, *arguments, contains="1 passed")
    run(hiss, "build", main, "--compiler", compiler, "--tools", tools, "-o", binary, *arguments, contains="BUILD")
    run(hiss, "build", main, "--compiler", compiler, "--tools", tools, "-o", binary, *arguments, contains="FRESH")

    os.environ["XDG_CACHE_HOME"] = str(directory / "cache")
    example = root / "examples/ownership.tp"
    run(compiler, example, "--explain-memory", contains="borrows payload")
    report = json.loads(run(compiler, example, "--explain-memory=json").stdout)
    kinds = {event["kind"] for fn in report["functions"] for event in fn["decisions"]}
    assert {"box_borrow", "box_adopt", "box_extract"} <= kinds, kinds
    for attempt in range(2):
        report = run(compiler, example, "--incremental", "--time-report", "-o", binary)
        stats = json.loads(report.stderr.split("taipanc timings: ")[1])
        if attempt:
            assert stats["module_hits"] and stats["function_hits"], stats
            assert stats["ownership_hits"] > 0 and stats["ownership_misses"] == 0, stats
        assert run(binary).stdout == "6\n6\n42\n42\n5\n"

    # Exercise long chains, nested ownership, both try paths and box loans
    # with the runtime and the emitted module under sanitizers.
    managed = directory / "managed.tp"
    managed.write_text(example.read_text().replace("def main()", "def sample()") + """
struct Link:
    value: Buffer
    next: Optional[Box[Link]]

def build(n: i64) -> Optional[Box[Link]]:
    head: Optional[Box[Link]] = None
    for i in range(n):
        head = Box[Link](Link(Buffer(2), head))
    return head

def chain() -> None:
    root: auto = build(20000)
    if root is not None:
        item: auto = *root
        print(item.value.length())

struct Values:
    a: Vec[i32]
    b: Buffer

def unwrap() -> Values:
    xs: auto = Vec[i32]()
    xs.append(33)
    b: auto = Buffer(2)
    b.write(0, 9)
    owner: auto = Box[Values](Values(xs, b))
    return *owner

def fields_test() -> None:
    fields: auto = unwrap()
    print(fields.a[0])
    print(fields.b.read(0))

def make(n: i64) -> Result[Buffer, str]:
    if n == 0:
        return Result.Err("empty")
    return Result.Ok(Buffer(n))

def wrap(n: i64) -> Result[Optional[Buffer], str]:
    b: auto = try make(n)
    b.write(0, 42)
    payload: Optional[Buffer] = b
    return Result.Ok(payload)

def results() -> None:
    for n in range(3):
        match wrap(n):
            case Result.Ok(b):
                if b is not None:
                    print(b.read(0))
            case Result.Err(e):
                print(e)

def read_then_take() -> Buffer:
    a: auto = Box[Buffer](Buffer(7))
    view: auto = *a
    print(view.length())
    return *a

def nested_take() -> Buffer:
    a: auto = Box[Box[Buffer]](Box[Buffer](Buffer(3)))
    inner: auto = *a
    return *inner

def loans() -> None:
    print(read_then_take().length())
    print(nested_take().length())

struct A:
    x: Optional[Box[B]]

struct B:
    y: Optional[Box[A]]

def mutual() -> None:
    a: auto = Box[A](A(Box[B](B(Box[A](A(None))))))
    x: auto = (*a).x
    if x is not None:
        print(1)

def views() -> None:
    xs: auto = Vec[i32]()
    xs.append(11)
    a: auto = Box[Vec[i32]](xs)
    vs: auto = *a
    s: Slice[i32] = vs[:]
    a = Box[Vec[i32]](Vec[i32]())
    print(s[0])

def main() -> None:
    views()
    loans()
    mutual()
    sample()
    chain()
    fields_test()
    results()
""")
    run(compiler, managed, "--emit-llvm", "-o", ir)
    run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
        *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"), "-I" + str(root / "runtime/include"),
        "-licuuc", "-licudata", "-lstdc++", "-lm", "-o", binary)
    assert run(binary).stdout == "11\n7\n7\n3\n1\n6\n6\n42\n42\n5\n2\n33\n9\nempty\n42\n42\n"

    failures = [
        ("def bad() -> None:\n    a: auto = make(1)\n    b: auto = a\n    a.data.write(0, 3)\n    print(b.data.read(0))\n", "live aggregate field"),
        ("def bad() -> None:\n    a: auto = make(1)\n    b: auto = a\n    a.native.add(1)\n    print(b.native.read())\n", "live aggregate field"),
        ("def bad() -> None:\n    a: auto = make(1)\n    b: auto = a.handle()\n    a.native.add(1)\n    print(b.read())\n", "live aggregate field"),
        ("def bad() -> None:\n    a: auto = make(1)\n    b: auto = a.replace_native()\n    b.add(1)\n    print(a.native.read())\n", "live aggregate field"),
        ("def bad() -> None:\n    a: auto = Outer(make(1), Buffer(1))\n    b: auto = a.replace_nested()\n    b.write(0, 1)\n    print(a.record.data.read(0))\n", "live aggregate field"),
        ("def bad(value: Record) -> None:\n    unsafe:\n        value.native.tag = 9\n", "fixed after adoption"),
        ("def bad(value: Record) -> None:\n    unsafe:\n        p: auto = &value.name\n", "address-of currently requires"),
        ("struct Bad:\n    value: Slice[i32]\ndef bad() -> Bad:\n    xs: Array[i32, 1] = [1]\n    return Bad(xs[:])\n", "function-local"),
    ]
    bad = directory / "bad.tp"
    for declaration, message in failures:
        bad.write_text("from records import Record, Outer, make\n" + declaration)
        try:
            run(compiler, bad, "--check", failure=True, contains=message)
        except AssertionError as error:
            raise AssertionError((declaration, message, str(error))) from error

    invalid_boxes = [
        ("""
def main() -> None:
    owner: auto = Box[Box[Buffer]](Box[Buffer](Buffer(1)))
    a: auto = *owner
    old: auto = *a
    for i in range(3):
        owner = Box[Box[Buffer]](Box[Buffer](Buffer(i + 1)))
        current: auto = *owner
        print(old.length())
        old = *current
""", "still live across a loop iteration"),
        ("""
def main() -> None:
    xs: auto = Vec[i32]()
    xs.append(11)
    a: auto = Box[Vec[i32]](xs)
    vs: auto = *a
    s: Slice[i32] = vs[:]
    outer: auto = Box[Box[Vec[i32]]](a)
    print(s[0])
""", "payload is borrowed"),
        ("def bad() -> None:\n    x: auto = Box[Buffer](Buffer(1))\n    b: auto = *x\n    outer: auto = Box[Box[Buffer]](x)\n    print(b.length())", "payload is borrowed"),
        ("def bad(b: Box[Buffer]) -> Buffer:\n    return *b", "borrowed parameter through Box"),
        ("def bad() -> None:\n    b: auto = Buffer(2)\n    owner: auto = Box[Buffer](b)\n    print(b.length())", "Box transfer conflicts with a live reference"),
        ("struct Duo:\n    a: Buffer\n    b: Buffer\ndef bad() -> None:\n    b: auto = Buffer(2)\n    owner: auto = Box[Duo](Duo(b, b))", "same resource twice"),
        ("def write(b: Buffer) -> None:\n    b.write(0, 1)\ndef bad(owner: Box[Buffer]) -> None:\n    b: auto = *owner\n    write(b)", "cannot mutate a borrowed Box field"),
        ("def bad() -> None:\n    b: auto = Buffer(1)\n    saved: Optional[Buffer] = b\n    b.write(0, 3)\n    if saved is not None:\n        print(saved.length())", "live aggregate field"),
        ("def bad() -> None:\n    xs: auto = Vec[Box[Buffer]]()", "managed children"),
    ]
    for declaration, message in invalid_boxes:
        bad.write_text("from alloc import Box\n" + declaration + "\n")
        run(compiler, bad, "--check", failure=True, contains=message)

print("nested managed fields, alias snapshots, receivers, inferred returns, native cleanup and Hiss passed")
