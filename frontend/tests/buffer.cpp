#include <iostream>
#include <stdexcept>
#include <string>
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"

namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void reject(const std::string& source, const char* message) {
    try { (void)taipan::analyze_source(source); }
    catch (const taipan::DiagnosticError& error) {
        require(std::string(error.what()).find(message) != std::string::npos, error.what());
        require(error.span.start < error.span.end && error.span.end <= source.size(), "invalid storage diagnostic span");
        return;
    }
    throw std::runtime_error("invalid storage source accepted");
}
}
int main() {
    try {
        using namespace taipan;
        const auto result = analyze_source(
            "def forward(b: Buffer) -> None:\n    change(b)\n"
            "def change(b: Buffer) -> None:\n    b.write(0, 255)\n"
            "def observe(b: Buffer) -> u32:\n    return b.read(0)\n"
            "def make(n: i64) -> Buffer:\n    return Buffer(n)\n"
            "def main() -> None:\n    b: Buffer = make(2)\n    forward(b)\n    print(observe(b))\n    print(b.length())\n");
        require(!result.semantics.types.is_copy_value(result.semantics.types.buffer()), "Buffer unexpectedly Copy");
        require(result.semantics.functions[0].parameters[0].access == AccessMode::InOut
                && result.semantics.functions[1].parameters[0].access == AccessMode::InOut
                && result.semantics.functions[2].parameters[0].access == AccessMode::Let,
                "Buffer parameter access inference lost");
        reject("def f() -> None:\n    b: Buffer = Buffer(-1)\n", "size must not be negative");
        reject("def f() -> None:\n    b: Buffer = Buffer()\n", "one size argument");
        reject("def f() -> None:\n    b: Buffer = Buffer(True)\n", "expected i64");
        reject("def f(b: Buffer) -> None:\n    b.write(0, 256)\n", "between 0 and 255");
        reject("def f(b: Buffer) -> None:\n    b.write(0, -1)\n", "out of range");
        reject("def f(b: Buffer) -> None:\n    b.read()\n", "argument count");
        reject("def f(b: Buffer) -> None:\n    b.copy()\n", "unknown Buffer method");
        const auto aggregate = analyze_source("struct A:\n    data: Buffer\n");
        require(aggregate.semantics.types.is_resource(aggregate.semantics.structures[0].type), "Buffer field ownership was lost");
        reject("struct Buffer:\n    value: i32\n", "reserved type name");
        reject("def Buffer() -> None:\n    return\n", "conflicts with type");
        reject("def __taipan_buffer_free() -> None:\n    return\ndef f() -> Buffer:\n    return Buffer(1)\n", "runtime symbol conflicts");
        const auto boxes = analyze_source(R"(from alloc import Box
def forward(b: Box[i32]) -> None:
    change(b)
def change(b: Box[i32]) -> None:
    *b = 7
def observe(b: Box[i32]) -> i32:
    return *b
def make() -> Box[i32]:
    return Box[i32](42)
def main() -> None:
    b: Box[i32] = make()
    before: i32 = observe(b)
    forward(b)
    print(before)
    print(*b)
)");
        const auto& types = boxes.semantics.types;
        const auto box = boxes.semantics.functions[0].parameters[0].type;
        require(types.is_box(box) && types.is_storage(box) && types.is_resource(box)
                && !types.is_copy_value(box) && !types.is_plain_data(box)
                && types.get(box).parameters.front() == types.i32(), "Box payload or ownership lost");
        require(boxes.semantics.functions[0].parameters[0].access == AccessMode::InOut
                && boxes.semantics.functions[1].parameters[0].access == AccessMode::InOut
                && boxes.semantics.functions[2].parameters[0].access == AccessMode::Let,
                "Box parameter access inference lost");
        (void)analyze_source(R"(import alloc as heap
from alloc import Box as Cell
struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value
    def set(self, value: T) -> None:
        self.value = value
struct Wrapper:
    data: heap.Box[Point]
struct Point:
    x: i32
    y: i32
def read[T](b: Cell[T]) -> T:
    return *b
def main() -> None:
    point: Cell[Point] = heap.Box[Point](Point(1, 2))
    *point = Point(3, 4)
    current: Point = read(point)
    a: auto = Cell[Array[i32, 2]]([1, 2])
    *a = [3, 4]
    user: Box[i32] = Box[i32](current.x)
    user.set((*point).y)
    print(user.get())
)");
        const std::string imported = "from alloc import Box\n";
        reject(imported + "def __taipan_alloc_x() -> None:\n    return\ndef f() -> Box[i32]:\n    return Box[i32](1)\n", "runtime symbol conflicts");
        const auto body = imported + "def f() -> None:\n    b: auto = Box[i32](42)\n    ";
        reject(body + "*b = True\n", "expected i32");
        reject(body + "b.set(7)\n", "unknown Box method");
        reject(body + "b.get()\n", "unknown Box method");
        reject(body + "b.read(0)\n", "unknown Box method");
        reject(body + "print(len(b))\n", "len requires");
        reject(body + "x: auto = Box(7)\n", "exactly one element type");
        reject(body + "x: auto = Box[i32]()\n", "one positional argument");
        reject(body + "x: auto = Box[i32](value=1)\n", "one positional argument");
        reject(body + "x: auto = Box[i32](False)\n", "expected i32");
        reject(body + "x: auto = Box[i32, bool](7)\n", "exactly one element type");
        for (const std::string element : {"str", "Buffer", "Box[i32]", "Vec[u8]", "i32*", "Slice[u8]", "Optional[i32]", "None"})
            reject(imported + "def f(b: Box[" + element + "]) -> None:\n    return\n", "plain data element");
        reject(imported + "struct Holder:\n    b: Box[Data]\nstruct Data:\n    name: str\n", "plain data element");
        reject(imported + "struct Node:\n    next: Box[Node]\n", "recursive value struct");
        std::cout << "Buffer and Box types, builtin signatures and inferred frontend access passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
