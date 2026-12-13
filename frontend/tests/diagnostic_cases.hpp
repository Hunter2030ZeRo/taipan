#pragma once

#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <stdexcept>
#include <string_view>

inline void test_diagnostic_cases() {
    using namespace taipan;
    auto check = [](std::string_view output, std::string_view expected) {
        if (!output.contains(expected))
            throw std::runtime_error("missing diagnostic text " + std::string(expected) + "\n" + std::string(output));
    };
    auto diagnose = [](std::string_view input, const ModuleOptions& modules = {}) {
        try { (void)analyze_source(input, {}, modules); }
        catch (const DiagnosticError& error) { return render_diagnostic(error, "test.tp", input); }
        throw std::runtime_error("expected a source diagnostic");
    };
    const auto arrow = diagnose("def main():\r\n    return\r\n");
    check(arrow, "test.tp:1:11: error[syntax]: expected `->`\n1 | def main():\n  |           ^\n");
    check(arrow, "help: Declare the return type");
    check(diagnose("def main() -> None:\n    x = 42\n"), "`count: auto = 1`");
    check(diagnose("def main() -> None:\n    print(42"), "error[lexer]: unclosed delimiter");

    // A resolved module may exist only in memory. Its local columns and text
    // must survive unwinding, independently of the entry file's source.
    const auto imported = diagnose("import data\n", {"main.tp", [](const ModuleRequest&) {
        return ModuleSource{"memory/data.tp", "def value() -> i32:\n\treturn missing\n"};
    }});
    check(imported, "memory/data.tp:2:9: error[semantic]: unknown local: missing");
    check(imported, "2 |         return missing\n  |                ^~~~~~~\n");

    const std::string source = "\tprint(\"한\", bad)\r\n";
    const auto offset = source.find("bad");
    const auto text = render_diagnostic({DiagnosticKind::Semantic, "bad argument", {offset, source.size()}},
                                        "utf8.tp", source);
    check(text, "utf8.tp:1:15:");
    check(text, "1 |         print(\"한\", bad)\n  |                     ^~~~\n");
    check(render_diagnostic({DiagnosticKind::Parse, "at EOF", {3, 3}}, "end.tp", "abc"),
          "end.tp:1:4: error[syntax]: at EOF\n1 | abc\n  |    ^\n");
    check(render_diagnostic({DiagnosticKind::Semantic, "Buffer mutation conflicts with a live read reference", {0, 1}},
                            "alias.tp", "a.write(0, 1)"), "help: Another binding still reads this storage.");
    DiagnosticError unavailable(DiagnosticKind::Semantic, "external diagnostic", {1, 2});
    unavailable.location = SourceLocation{"other.tp", 9, 5};
    const auto external = render_diagnostic(unavailable, "root.tp", "unrelated");
    check(external, "other.tp:9:5:");
    if (external.contains("unrelated")) throw std::runtime_error("incorrect source excerpt for external diagnostic");
}
