#include "taipan/support/diagnostic.hpp"

#include <algorithm>
#include <format>

namespace taipan {
SourceLocation SourceLocation::at(std::string_view path, std::string_view source,
                                  std::size_t offset, std::string* excerpt) {
    offset = std::min(offset, source.size());
    const auto line = 1 + std::count(source.begin(), source.begin() + offset, '\n');
    const auto newline = offset ? source.rfind('\n', offset - 1) : std::string_view::npos;
    const auto begin = newline == std::string_view::npos ? 0 : newline + 1;
    if (excerpt) {
        const auto text = source.substr(begin, source.find('\n', begin) - begin);
        // Bound diagnostic output even for a generated file on a single line.
        *excerpt = text.size() <= 4096 ? text : std::string_view{};
        if (excerpt->ends_with('\r')) excerpt->pop_back();
    }
    return {std::string(path), static_cast<std::size_t>(line), offset - begin + 1};
}

namespace {
std::string_view stage(DiagnosticKind kind) {
    switch (kind) {
    case DiagnosticKind::Lex: return "lexer";
    case DiagnosticKind::Parse: return "syntax";
    case DiagnosticKind::Semantic: return "semantic";
    case DiagnosticKind::Internal: return "internal";
    }
    return "unknown";
}

std::string_view hint(std::string_view message) {
    if (message == "expected `->`" || message == "main must explicitly return None")
        return "Declare the return type explicitly. A function without a result uses `-> None`, as in `def main() -> None:`.";
    if (message == "expected `:` after parameter name")
        return "Write the parameter name before its type, as in `count: i32`.";
    if (message == "expected `:`" || message == "expected `:` after condition" ||
        message == "expected `:` after while condition" || message == "expected `:` after for iterable")
        return "End the block header with `:` and indent its body on the next line.";
    if (message == "inconsistent indentation" || message.starts_with("expected indented"))
        return "Indent nested statements consistently. Use four spaces per level and align statements in the same block.";
    if (message == "unclosed delimiter")
        return "Check the highlighted opening delimiter for a missing `)` or `]`.";
    if (message.starts_with("unknown assignment target: "))
        return "Declare a new local with a type or `auto`, as in `count: auto = 1`. Use `=` alone for reassignment.";
    if (message == "unknown local: true" || message == "unknown local: false")
        return "Boolean literals are spelled `True` and `False`.";
    if (message.starts_with("unknown local: "))
        return "Check the spelling and make sure the name is declared in this scope before use.";
    if (message.starts_with("cannot find module '"))
        return "Place the module under the entry file's directory or add its search root with `--module-path DIR`.";
    if (message.ends_with("mutation conflicts with a live read reference") ||
        message.ends_with("mutation conflicts with a live aggregate field or read reference"))
        return "Another binding still reads this storage. Finish those reads before changing the value.";
    if (message.ends_with("conflicts with a live Task capture"))
        return "A running task can still access this value. Call `task.join()` before changing or transferring it.";
    if (message.starts_with("cannot return a Slice borrowing a function-local"))
        return "The backing storage ends when this function returns. Consider taking a `Slice[T]` from the caller and returning a subslice.";
    if (message.ends_with("requires unsafe"))
        return "Use a safe wrapper when available. For low-level access, verify the operation's safety before using an `unsafe:` block.";
    if (message.starts_with("expected bool, got "))
        return "Use a comparison such as `count != 0` or explicitly convert a supported value with `bool(value)`.";
    return {};
}

// Use the standard formatter's estimated display width for UTF-8. A field as
// wide as the byte length adds one padding byte for each excess byte.
std::size_t display_width(std::string_view text) {
    if (text.empty()) return 0;
    return 2 * text.size() - std::formatted_size("{:<{}}", text, text.size());
}

std::size_t append_text(std::string& out, std::string_view text, std::size_t column) {
    while (!text.empty()) {
        const auto part = text.substr(0, text.find('\t'));
        for (unsigned char c : part) out += c < 32 || c == 127 ? '?' : static_cast<char>(c);
        column += display_width(part);
        if (part.size() == text.size()) break;
        const auto spaces = 8 - column % 8;
        out.append(spaces, ' ');
        column += spaces;
        text.remove_prefix(part.size() + 1);
    }
    return column;
}
}

std::string render_diagnostic(const DiagnosticError& error, std::string_view input_path, std::string_view source) {
    std::string fallback;
    const bool annotated = error.location && error.location->line && error.location->column;
    const auto origin = annotated ? *error.location : SourceLocation::at(input_path, source, error.span.start, &fallback);
    const std::string_view path = origin.path.empty() || origin.path == "<memory>" ? input_path : origin.path;
    const std::string_view line = annotated ? error.excerpt : fallback;
    auto out = std::format("{}:{}:{}: error[{}]: {}\n", path, origin.line, origin.column, stage(error.kind), error.what());
    const auto start = origin.column - 1;
    if (!line.empty() && start <= line.size() && (error.span.start || error.span.end)) {
        const auto length = error.span.end > error.span.start ? error.span.end - error.span.start : 0;
        auto end = start + std::min(length, line.size() - start);
        // A lexer error may cover just the first byte of a UTF-8 character.
        while (end < line.size() && (line[end] & 0xc0) == 0x80) ++end;
        const auto number = std::to_string(origin.line);
        out += number + " | ";
        const auto before = append_text(out, line.substr(0, start), 0);
        const auto after = append_text(out, line.substr(start, end - start), before);
        append_text(out, line.substr(end), after);
        out += "\n" + std::string(number.size(), ' ') + " | " + std::string(before, ' ') + '^';
        if (after > before + 1) out.append(after - before - 1, '~');
        out += '\n';
    }
    if (const auto help = hint(error.what()); !help.empty()) out += std::format("help: {}\n", help);
    return out;
}
}
