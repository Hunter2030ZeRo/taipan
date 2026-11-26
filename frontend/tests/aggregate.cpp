#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void reject(const std::string& source, std::string_view expected) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) { require(std::string_view(error.what()).find(expected) != std::string_view::npos, error.what()); return; }
    throw std::runtime_error("invalid managed aggregate accepted");
}
}
int main() {
    try {
        const std::string source = R"(struct Label:
    text: str
struct Document:
    label: Label
    data: Buffer
    def reset(self) -> None:
        self.data = Buffer(1)
    def get(self) -> Buffer:
        return self.data
struct Box[T]:
    value: T
    def get(self) -> T:
        return self.value
def create() -> Document:
    return Document(Label("name"), Buffer(1))
def use() -> None:
    boxed: Box[Document] = Box(create())
    print(boxed.get().get().read(0))
)";
        const auto result = analyze_source(source);
        bool document = false, label = false;
        for (const auto& structure : result.semantics.structures) {
            const auto name = result.semantics.types.name(structure.type);
            if (name == "Document") { document = true; require(result.semantics.types.has_mutable_resource(structure.type), "nested Buffer lost"); }
            if (name == "Label") { label = true; require(!result.semantics.types.has_mutable_resource(structure.type), "immutable string is mutable"); }
            require(result.semantics.types.is_resource(structure.type), "nested resource classification missing");
            require(!result.semantics.types.is_copy_value(structure.type), "managed aggregate treated as scalar copy");
        }
        require(document && label, "nominal types missing");
        require(result.semantics.functions[0].mutates_receiver, "resource field replacement did not update the receiver");
        require(format_source(format_source(source)) == format_source(source), "managed struct formatting not stable");
        (void)lint_source(source);
        const std::string record = "struct Record:\n    data: Buffer\n";
        reject(record + "def f(value: Optional[Record]) -> None:\n    return\n", "aggregate ownership");
        reject(record + "enum Bad:\n    Value(record: Record)\n", "aggregate ownership");
        reject("struct Bad:\n    pointer: i32*\n", "scalar-only value struct");
        reject("struct Bad:\n    view: Slice[i32]\n", "aggregate lifetime");
        reject("struct A:\n    b: B\nstruct B:\n    a: A\n    name: str\n", "recursive value struct");
        std::cout << "LLVM-free managed aggregate frontend checks passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
