"""Own fixed Buffer arrays and record vectors. Check field-view lifetimes."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

compiler, clang, runtime, root, work = [Path(p).resolve() for p in sys.argv[1:6]]
embedded = sys.argv[6].upper() in ("ON", "TRUE", "1")


def run(*args, error=None):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    if error is None:
        assert result.returncode == 0, (args, result.stderr)
    else:
        assert result.returncode > 0 and error in result.stderr, (args, error, result.stderr)
        assert "internal compiler error" not in result.stderr
    return result


with tempfile.TemporaryDirectory(prefix="record loans ", dir=work) as directory:
    base = Path(directory)
    os.environ.update(XDG_CACHE_HOME=str(base / "cache"), ASAN_OPTIONS="detect_leaks=1", UBSAN_OPTIONS="halt_on_error=1")
    binary, ir, bad = base / "run", base / "test.ll", base / "invalid.tp"
    source = base / "main.tp"
    for name in ["native.h", "native.c", "binding.tp"]:
        (base / name).write_bytes((root / "examples/resources" / name).read_bytes())
    native = base / "native.o"
    run(clang, "-c", base / "native.c", "-o", native)
    libs = ["-pthread", "-licuuc", "-licudata", "-lm", "-o", binary]
    example = root / "examples/storage-contracts.tp"
    for fixture, expected in [
        (example, "42\n97\n98\n0\n"),
        ("native-loans.tp", "11\n42\n11\n2\n24\n60\n42\n11\n11\n0\n"),
        ("native-nested-loans.tp", "43\n40\n5\n42\n5\n8\n15\n47\n12\n12\n12\n4\n4\n0\n"),
        ("native-guard-loans.tp", "42\n42\n2\n7\n40\n42\n42\n42\n40\n5\n9\n8\n8\n0\n"),
        ("native-lock-borrows.tp", "42\n34\n42\n12\n2\n2\n0\n"),
        ("native-lock-aliases.tp", "10\n10\n77\n77\n77\n77\n77\n81\n"),
    ]:
        source.write_bytes((root / "tests" / fixture).read_bytes())
        if embedded:
            for attempt in range(2):
                report = run(compiler, source, "--incremental", "--time-report", "--link-object", native, "-o", binary)
                stats = json.loads(report.stderr.split("taipanc timings: ")[1])
                if attempt:
                    assert stats["ownership_hits"] and not stats["ownership_misses"] and stats["slice_hits"], stats
                assert run(binary).stdout == expected
        run(compiler, source, "--emit-llvm", "-o", ir)
        if fixture == example:
            report = json.loads(run(compiler, source, "--explain-memory=json").stdout)
            contracts = {f["name"]: f["memory_contract"] for f in report["functions"]}
            assert contracts["tail"]["outputs"] == [{
                "target": "result", "kind": "view", "fields": [], "parameter": 0, "parameter_fields": [0]}]
            assert contracts["tail"]["accesses"] == [{"parameter": 0, "fields": [0]}]
            assert not contracts["tail"]["writes"]
            assert contracts["Packet.reset"]["writes"] == [{"parameter": 0, "fields": [1]}]
        if fixture == "native-lock-aliases.tp":
            report = json.loads(run(compiler, source, "--explain-memory=json").stdout)
            loans = {f["name"]: f["lock_borrows"] for f in report["functions"]}
            assert loans["via"] == loans["put"] == [{
                "lock": 0, "lock_fields": [0, 0], "fields": [0], "parameter": 1, "parameter_fields": []}]
            assert loans["writer"][0]["parameter_fields"] == [0]
        if fixture == "native-lock-borrows.tp":
            report = json.loads(run(compiler, source, "--explain-memory=json").stdout)
            loans = {f["name"]: f["lock_borrows"] for f in report["functions"]}
            assert loans["recurse"] == [{"lock": 0, "fields": [0], "parameter": 1, "parameter_fields": [1]}]
            assert loans["update"] == [{"lock": 0, "fields": [1], "parameter": 1, "parameter_fields": [0]}]
            assert not loans["work"]
        if fixture == "native-guard-loans.tp":
            report = run(compiler, source, "--explain-memory").stdout
            assert "exclusive read; unlock checked on every exit" in report
            assert "shared read; unlock checked on every exit" in report
            assert "exclusive loan of Box[Vec[Row]]" in report
            # Check the actual ABI flag at each read, independent of function order.
            for lock, flag in [("lock.read()", 1), ("plain.read()", 0)]:
                offset = source.read_text().index(lock)
                assert re.search(rf"call ptr @__taipan_sync_lock\(ptr [^,]+, i32 {flag}, i64 {offset}\)", ir.read_text())
        run(clang, "-O3", ir, native, runtime, *libs)
        assert run(binary).stdout == expected
        ir.write_text(re.sub(r"(?m)^(define .*) \{$", r"\1 sanitize_address {", ir.read_text()))
        run(clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", ir,
            base / "native.c", *sorted((root / "runtime/src").glob("*.c")), "-I" + str(root / "frontend/include"),
            "-I" + str(root / "runtime/include"), *libs)
        assert run(binary).stdout == expected

    # Zero is a valid native representation, including in a mixed set of
    # drop flags. Rebinding the vector must keep the prior read alive.
    handles = base / "handles.tp"
    handles.write_text("""@resource(release)
struct Handle:
    code: i32
    def get(self) -> i32:
        unsafe:
            return self.code

def release(h: Handle) -> None:
    print(h.get())

struct Pair:
    first: Handle
    second: Handle

@no_alloc
def peek(xs: Vec[Pair]) -> i32:
    return xs[0].first.get()

def main() -> None:
    xs: auto = Vec[Pair]()
    unsafe:
        xs.append(Pair(Handle(0), Handle(1)))
    assert(peek(xs) == 0)
    unsafe:
        xs[0] = Pair(Handle(2), Handle(3))
    p: auto = xs.pop()
    xs.append(p)
    a: auto = xs[0]
    xs = Vec[Pair]()
    assert(a.first.get() == 2)
""")
    run(compiler, handles, "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, *libs)
    assert sorted(run(binary).stdout.splitlines()) == ["0", "1", "2", "3"]

    row = """from binding import NativeBuffer, create
struct Row:
    item: NativeBuffer
"""
    stored = row + """def bad() -> None:
    rows: auto = Vec[Row]()
    h: auto = create(42)
    old: auto = h
    rows.append(Row(h))
"""
    view = """struct View:
    data: Slice[i32]
"""
    task = """from std.concurrent import Task, Executor
""" + row + """def read(rows: Vec[Row]) -> i32:
    return rows[0].item.read()
"""
    job = task + """def bad(rows: Vec[Row]) -> None:
    e: auto = Executor(mode="thread")
    alias: auto = rows
    v: auto = rows[:]
    item: auto = v[0]
    j: auto = Task(read, rows, executor=e)
"""
    guard = """from std.concurrent import Task, Executor
from std.sync import Mutex, RwLock
from alloc import Box
from binding import NativeBuffer, create

struct Row:
    item: NativeBuffer
    data: Slice[i32]

struct View:
    data: Slice[i32]

def build(data: Slice[i32]) -> Vec[Row]:
    rows: auto = Vec[Row]()
    rows.append(Row(create(2), data))
    return rows

"""
    contract = """from std.sync import Mutex, RwLock

struct View:
    data: Slice[i32]

struct Pair:
    first: Slice[i32]
    second: Slice[i32]

def save(lock: Mutex[Vec[View]], data: Slice[i32]) -> None:
    with lock.lock() as rows:
        rows.append(View(data[1:]))

def relay(p: Pair, lock: Mutex[Vec[View]]) -> None:
    save(lock, p.second)

def get(lock: Mutex[Vec[View]]) -> i32:
    with lock.lock() as rows:
        return rows[0].data[0]

"""
    local_lock = contract + """def bad() -> None:
    xs: auto = Vec[i32]()
    lock: auto = Mutex[Vec[View]](Vec[View]())
"""
    aliases = (root / "tests/native-lock-aliases.tp").read_text()
    library = example.read_text()
    # Import the same types from a normal source module. The returned field
    # may borrow either input, including a version replaced by the caller.
    (base / "window.tp").write_text(library.split("def main()")[0] + """
struct Selection:
    data: Slice[u8]

def select(a: Packet, b: Packet, flag: bool) -> Selection:
    if flag:
        return Selection(tail(a))
    return Selection(tail(b))

def recurse(packet: Packet, n: i32) -> Slice[u8]:
    if n == 0:
        return tail(packet)
    return recurse(packet, n - 1)
""")
    client = """from window import Packet, select, recurse
from std.sync import Mutex

def main() -> None:
    a: auto = Packet(Buffer(3), Buffer(1))
    b: auto = Packet(Buffer(3), Buffer(1))
    a.data.write(2, 99)
    b.data.write(2, 10)
    chosen: auto = select(a, b, False)
    a.reset()
    b = Packet(Buffer(3), Buffer(1))
    print(chosen.data[0])
    print(recurse(a, 5)[0])
    m: auto = Mutex[Buffer](Buffer(3))
    with m.lock() as data:
        data.write(1, 255)
        s: auto = data[::-1]
        print(s[1])
"""
    source.write_text(client)
    run(compiler, source, "--emit-llvm", "-o", ir)
    run(clang, "-O3", ir, runtime, *libs)
    assert run(binary).stdout == "10\n99\n255\n"
    invalid = [
        (client.replace("    a.reset()", "    a.data.write(0, 0)"), "live aggregate"),
        (client.replace("    a.reset()", "    b.data.write(0, 0)"), "live aggregate"),
        (library.replace("    values = List(Vec[i32]())", "    values.push(9)"), "live aggregate"),
        (library.replace("    packet.reset()", "    alias: auto = packet\n    alias.data.write(0, 0)"), "live aggregate"),
        (library.replace("    return packet.payload()[1:]", "    return Packet(Buffer(3), Buffer(1)).payload()"), "cannot return a Slice"),
        (library + """
def local(flag: bool, packet: Packet) -> Slice[u8]:
    if flag:
        return tail(packet)
    return Buffer(3)[:]""", "cannot return a Slice"),
        (library + """
def reuse() -> None:
    keep: auto = tail(Packet(Buffer(3), Buffer(1)))
    for i in range(3):
        current: auto = tail(Packet(Buffer(3), Buffer(1)))
        print(keep[0])
        keep = current
    print(keep[0])""", "loop iteration"),
        ("""from std.sync import Mutex

def escape(m: Mutex[Buffer]) -> Slice[u8]:
    with m.lock() as data:
        return data[:]""", "cannot return a Slice"),
        ("""from std.concurrent import Executor, Task

struct Chunk:
    data: Slice[u8]

def consume(s: Vec[Chunk]) -> None:
    print(s[0].data[0])

def view(b: Buffer) -> Slice[u8]:
    return b[:]

def run() -> None:
    b: auto = Buffer(1)
    data: auto = Vec[Chunk]()
    data.append(Chunk(view(b)))
    e: auto = Executor(mode="thread")
    job: auto = Task(consume, data, executor=e)
    b.write(0, 7)
    job.join()""", "live Task"),
        (aliases.replace("    print(get(alias))", "    xs.append(2)\n    print(get(alias))"), "live aggregate"),
        (aliases.replace("    print(get(new))", "    ys.append(2)\n    print(get(new))"), "live aggregate"),
        (aliases.replace("group(obj, obj, xs[:])", "group(same, same, xs[:])"), "live Task"),
        (aliases.replace("State(Locks(lock, other))", "State(Locks(lock, lock))"), "live Task"),
        (aliases.replace("    j.join()", "    ys.append(5)\n    j.join()"), "live Task"),
        (aliases.replace("xs: Array[i32, 2] = [10, 81]", "xs: auto = Vec[i32]()")
                .replace("    with lock.read()", "    xs.append(5)\n    with lock.read()"), "live aggregate"),
        (aliases + """
def escape(obj: State) -> None:
    xs: Array[i32, 2] = [1, 2]
    via(obj, xs[:])""", "caller-owned lock"),
        (aliases + """
def escape() -> State:
    xs: Array[i32, 2] = [1, 2]
    lock: auto = Mutex[Vec[View]](Vec[View]())
    obj: auto = State(Locks(lock, lock))
    save(chosen(obj), xs[:])
    return obj""", "function-local"),
        (contract + """def bad(lock: Mutex[Vec[View]]) -> None:
    xs: Array[i32, 2] = [1, 2]
    relay(Pair(xs[:], xs[:]), lock)""", "caller-owned lock"),
        (contract + """def bad() -> Mutex[Vec[View]]:
    xs: Array[i32, 2] = [1, 2]
    lock: auto = Mutex[Vec[View]](Vec[View]())
    save(lock, xs[:])
    return lock""", "function-local"),
        (local_lock + """    old: auto = lock
    save(lock, xs[:])
    xs.append(2)
    print(get(old))""", "live aggregate"),
        (local_lock + """    for i in range(3):
        a: Array[i32, 2] = [1, 2]
        save(lock, a[:])
    print(get(lock))""", "loop iteration"),
        (local_lock + """    save(lock, xs[:])
    a: Array[i32, 2] = [1, 2]
    save(lock, a[:])
    xs.append(1)
    print(get(lock))""", "live aggregate"),
        (local_lock + """    if len(xs) == 0:
        save(lock, xs[:])
    xs.append(1)
    print(get(lock))""", "live aggregate"),
        ("from std.concurrent import Task, Executor\n" + local_lock + """    e: auto = Executor(mode="thread")
    job: auto = Task(get, lock, executor=e)
    save(lock, xs[:])
    print(job.join())""", "live Task"),
        ("from std.concurrent import Task, Executor\n" + local_lock + """    save(lock, xs[:])
    e: auto = Executor(mode="thread")
    job: auto = Task(get, lock, executor=e)
    xs.append(2)
    print(job.join())""", "live Task"),
        (guard + """def bad() -> Box[Vec[Row]]:
    a: Array[i32, 1] = [1]
    return Box[Vec[Row]](build(a[:]))""", "function-local"),
        (guard + """def bad() -> Mutex[Vec[Row]]:
    a: Array[i32, 1] = [1]
    return Mutex[Vec[Row]](build(a[:]))""", "function-local"),
        (guard + """def bad(lock: Mutex[Vec[Row]]) -> None:
    a: Array[i32, 1] = [1]
    with lock.lock() as rows:
        rows.append(Row(create(1), a[:]))""", "caller-owned lock"),
        (guard + """def bad() -> None:
    a: auto = Vec[i32]()
    lock: auto = Mutex[Vec[View]](Vec[View]())
    with lock.lock() as rows:
        rows.append(View(a[:]))
    a.append(3)
    with lock.lock() as rows:
        print(rows[0].data[0])""", "live aggregate"),
        (guard + """def bad(lock: RwLock[Vec[Row]]) -> None:
    with lock.read() as rows:
        item: auto = rows.pop()""", "read-only"),
        (guard + """def bad(owner: Box[Vec[Row]]) -> None:
    lock: auto = Mutex[Vec[Row]](*owner)""", "borrowed Box field"),
        (guard + """def bad(lock: Mutex[Vec[Row]]) -> Row:
    with lock.lock() as rows:
        return rows[0]""", "borrowed Vec resource"),
        (guard + """def bad(lock: Mutex[Vec[Row]]) -> Slice[i32]:
    with lock.lock() as rows:
        return rows[0].data""", "protected Vec"),
        (guard + """def bad(s: Slice[i32]) -> None:
    rows: auto = build(s)
    box: auto = Box[Vec[Row]](rows)
    print(rows[0].item.read())""", "transfer conflicts"),
        (guard + """def peek(owner: Box[Vec[Row]]) -> i32:
    rows: auto = *owner
    return rows[0].item.read()

def bad(owner: Box[Vec[Row]]) -> None:
    pool: auto = Executor(mode="pool", workers=2)
    rows: auto = *owner
    t: auto = Task(peek, owner, executor=pool)
    print(rows[0].item.read())
    print(t.join())""", "exclusively borrowed"),
        (guard + """def peek(lock: Mutex[Vec[Row]]) -> i32:
    with lock.lock() as rows:
        return rows[0].data[0]

def bad() -> None:
    a: auto = Vec[i32]()
    lock: auto = Mutex[Vec[Row]](build(a[:]))
    pool: auto = Executor(mode="pool", workers=2)
    t: auto = Task(peek, lock, executor=pool)
    a.append(1)
    print(t.join())""", "live Task"),
        (guard + """def bad() -> None:
    lock: auto = Mutex[Vec[View]](Vec[View]())
    for i in range(3):
        a: Array[i32, 1] = [1]
        with lock.lock() as rows:
            rows.append(View(a[:]))
    with lock.lock() as rows:
        print(rows[0].data[0])""", "loop iteration"),
        (guard + """def bad() -> None:
    a: auto = Vec[i32]()
    lock: auto = Mutex[Vec[Row]](Vec[Row]())
    with lock.lock() as rows:
        rows = build(a[:])
    a.append(3)
    with lock.lock() as rows:
        print(rows[0].data[0])""", "live aggregate"),
        (guard + """def bad() -> None:
    a: auto = Vec[i32]()
    owner: auto = Box[Vec[Row]](build(a[:]))
    a.append(1)
    rows: auto = *owner
    print(rows[0].data[0])""", "live aggregate"),
        (guard + """def bad() -> None:
    a: auto = Vec[i32]()
    lock: auto = Mutex[Vec[View]](Vec[View]())
    alias: auto = lock
    with lock.lock() as rows:
        rows.append(View(a[:]))
    a.append(3)
    with alias.lock() as rows:
        print(rows[0].data[0])""", "live aggregate"),
        (job + "    print(read(alias))\n    print(j.join())", "exclusively borrowed"),
        (job + "    print(item.item.read())\n    print(j.join())", "exclusively borrowed"),
        (job + "    Task(read, rows, executor=e)\n    print(j.join())", "exclusively borrowed"),
        (task + """def use(a: Vec[Vec[Row]], b: Vec[Vec[Row]]) -> None:
    e: auto = Executor(mode="thread")
    j: auto = Task(read, a[0], executor=e)
    print(read(b[0]))
    print(j.join())
def bad(xs: Vec[Vec[Row]]) -> None:
    use(xs, xs)""", "overlapping"),
        (view + """def bad() -> Vec[Vec[View]]:
    a: Array[i32, 1] = [1]
    rows: auto = Vec[View]()
    grid: auto = Vec[Vec[View]]()
    grid.append(rows)
    grid[0].append(View(a[:]))
    return grid""", "function-local"),
        (view + """def bad() -> Slice[i32]:
    a: Array[i32, 1] = [1]
    rows: auto = Vec[View]()
    rows.append(View(a[:]))
    return rows[::-1][0].data""", "function-local"),
        ("from std.concurrent import Task, Executor\n" + view + """def read(items: Vec[View]) -> i32:
    return items[0].data[0]
def bad() -> None:
    xs: auto = Vec[i32]()
    items: auto = Vec[View]()
    items.append(View(xs[:]))
    e: auto = Executor(mode="pool", workers=2)
    x: auto = Task(read, items, executor=e)
    y: auto = Task(read, items, executor=e)
    print(x.join())
    xs.append(1)
    print(y.join())""", "live Task"),
        ("""from std.sync import Mutex
struct View:
    data: Slice[i32]
def bad() -> None:
    xs: auto = Vec[View]()
    guard: auto = Mutex[Vec[i32]](Vec[i32]())
    with guard.lock() as vec:
        xs.append(View(vec[:]))
    print(xs[0].data[0])""", "protected Vec"),
        (stored + "    print(old.read())", "transfer conflicts"),
        # The inlined grow path would invalidate the borrow before insertion.
        (stored + "    rows.append(rows[0])", "borrowed resource is still live"),
        (stored + "    other: auto = Vec[Row]()\n    other.append(rows[0])", "transfer a borrowed"),
        (stored + "    r: auto = rows[0]\n    r.item.add(1)", "borrowed"),
        (stored + """    r: auto = rows[0]
    rows[0] = Row(create(7))
    print(r.item.read())""", "still live"),
        (stored + """    other: auto = rows
    r: auto = other[0]
    rows.pop()
    print(r.item.read())""", "still live"),
        (row + """def bad(rows: Vec[Row]) -> NativeBuffer:
    return rows[0].item""", "use pop()"),
        (row + """def bad(h: NativeBuffer) -> None:
    rows: auto = Vec[Row]()
    rows.append(Row(h))""", "borrowed parameter"),
        (row + """struct Pair:
    a: NativeBuffer
    b: NativeBuffer
def bad() -> None:
    rows: auto = Vec[Pair]()
    h: auto = create(7)
    rows.append(Pair(h, h))""", "same resource twice"),
        (row + """def bad(s: Slice[Row]) -> Row:
    return s[0]""", "use pop()"),
        (stored + """    grid: auto = Vec[Vec[Row]]()
    grid.append(rows)
    print(len(rows))""", "transfer conflicts"),
        (stored + """    grid: auto = Vec[Vec[Row]]()
    grid.append(rows)
    child: auto = grid[0]
    child.pop()""", "cannot mutate a borrowed"),
        (stored + """    grid: auto = Vec[Vec[Row]]()
    grid.append(rows)
    old_row: auto = grid[:][0]
    grid[0] = Vec[Row]()
    print(len(old_row))""", "still live"),
        (view + """def bad() -> Vec[View]:
    a: Array[i32, 1] = [1]
    xs: auto = Vec[View]()
    xs.append(View(a[:]))
    return xs""", "function-local"),
        (view + """def bad(xs: Vec[View]) -> None:
    a: Array[i32, 1] = [1]
    xs.append(View(a[:]))""", "caller-owned"),
        (view + """def bad(flag: bool, s: Slice[i32]) -> View:
    xs: auto = Vec[View]()
    xs.append(View(s))
    if flag:
        a: Array[i32, 1] = [1]
        xs[0] = View(a[:])
    return xs.pop()""", "function-local"),
        (view + """def bad() -> None:
    a: auto = Vec[i32]()
    a.append(1)
    xs: auto = Vec[View]()
    xs.append(View(a[:]))
    v: auto = xs.pop()
    a.append(2)
    print(v.data[0])""", "live aggregate"),
        (view + """def bad() -> None:
    xs: auto = Vec[View]()
    for i in range(3):
        a: Array[i32, 1] = [1]
        xs.append(View(a[:]))
    print(xs[0].data[0])""", "loop iteration"),
    ]
    for program, diagnostic in invalid:
        bad.write_text(program + "\n")
        run(compiler, bad, "--check", error=diagnostic)
