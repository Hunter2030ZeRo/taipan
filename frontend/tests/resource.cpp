#include "taipan/frontend.hpp"
#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>

using namespace taipan;
namespace {
const std::string binding = R"(@extern("C")
def native_create(value: i32) -> i32*
@reads(handle)
@noescape(handle)
@no_alloc
@extern("C")
def native_read(handle: i32*) -> i32
@read_write(handle)
@noescape(handle)
@no_alloc
@extern("C")
def native_write(handle: i32*, value: i32) -> None
@extern("C")
def native_destroy(handle: i32*) -> None

@resource(release_buffer)
struct NativeBuffer:
    handle: i32*
    def read(self) -> i32:
        unsafe:
            return native_read(self.handle)
    def write(self, value: i32) -> None:
        unsafe:
            native_write(self.handle, value)

def release_buffer(value: NativeBuffer) -> None:
    unsafe:
        native_destroy(value.handle)

def create(value: i32) -> NativeBuffer:
    unsafe:
        return NativeBuffer(native_create(value))
)";
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void reject(std::string_view source, std::string_view expected) {
    try { (void)analyze_source(source); }
    catch (const DiagnosticError& error) {
        require(std::string_view(error.what()).find(expected) != std::string_view::npos, error.what()); return;
    }
    throw std::runtime_error("invalid resource declaration accepted");
}
}
int main() {
    try {
        const auto result = analyze_source(binding + "def use(value: NativeBuffer) -> i32:\n    return value.read()\n");
        for (const auto& structure : result.semantics.structures) {
            require(result.semantics.types.is_resource(structure.type), "resource classification missing");
            require(!result.semantics.types.is_copy_value(structure.type), "resource was classified as an ordinary value");
            require(result.semantics.types.get(structure.type).releaser.has_value(), "release function missing");
        }
        require(result.semantics.functions[1].parameters[0].access == AccessMode::Let, "reads contract did not narrow access");
        require(result.semantics.functions[2].parameters[0].access == AccessMode::InOut, "read_write contract missing");
        require(result.semantics.functions[4].parameters[0].access == AccessMode::Let, "read receiver should remain read-only");
        require(result.semantics.functions[5].parameters[0].access == AccessMode::InOut, "resource mutation was not inferred");
        require(format_source(format_source(binding)) == format_source(binding), "resource formatting is not stable");
        (void)lint_source(binding);
        ForeignResolver resolver = [](const AstImport&) {
            ForeignModule module;
            module.functions.push_back({"peek", "peek", "i32", {{"i32*", false}}, {{ForeignAccess::Read, true}}});
            return module;
        };
        const auto imported = analyze_source("import c \"virtual.h\" as c\ndef load(p: i32*) -> i32:\n    unsafe:\n        return c.peek(p)\n", resolver);
        require(imported.semantics.functions[1].foreign_contracts[0].noescape, "host-provided noescape was lost");
        require(imported.semantics.functions[1].parameters[0].access == AccessMode::Let
                && imported.semantics.functions[0].parameters[0].access != AccessMode::InOut, "host-provided reads was lost");
        reject("@reads()\n@extern(\"C\")\ndef read(p: i32*) -> None\n", "pointer parameter names");
        reject("@reads(missing)\n@extern(\"C\")\ndef read(p: i32*) -> None\n", "pointer parameter name");
        reject("@reads(p)\n@extern(\"C\")\ndef read(p: i32) -> None\n", "pointer parameter name");
        reject("@reads(p)\n@writes(p)\n@extern(\"C\")\ndef read(p: i32*) -> None\n", "duplicate pointer access");
        reject("@noescape(p, p)\n@extern(\"C\")\ndef read(p: i32*) -> None\n", "duplicate noescape");
        reject("@reads(p)\ndef read(p: i32*) -> None:\n    return\n", "external function");
        reject("@resource()\nstruct R:\n    handle: i32*\n", "exactly one");
        reject("@resource(missing)\nstruct R:\n    handle: i32*\n", "known release");
        reject("@resource(drop)\nstruct R:\n    handle: i32*\ndef drop(value: i32*) -> None:\n    return\n", "taking the resource struct");
        reject(binding + "def bad(value: NativeBuffer) -> None:\n    release_buffer(value)\n", "automatic cleanup");
        reject(binding + "def bad() -> NativeBuffer:\n    return NativeBuffer(native_create(1))\n", "adopting an external resource");
        reject(binding + "def bad(value: NativeBuffer) -> i32*:\n    return value.handle\n", "fields require unsafe");
        reject(binding + "def bad(value: NativeBuffer, p: i32*) -> None:\n    unsafe:\n        value.handle = p\n", "fixed after adoption");
        reject(binding + "def bad(value: NativeBuffer) -> i32**:\n    unsafe:\n        return &value.handle\n", "addresses are not exposed");
        (void)taipan::analyze_source(binding + "def observe(value: Optional[NativeBuffer]) -> None:\n    return\n");
        reject(binding + "def bad() -> None:\n    unsafe:\n        native_read(native_create(1))\n    native_read(native_create(1))\n", "FFI call requires unsafe");
        std::cout << "LLVM-free resource contract checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
