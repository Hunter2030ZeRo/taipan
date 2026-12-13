#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <optional>

#include "taipan/support/span.hpp"

namespace taipan {
struct SourceLocation {
    std::string path;
    std::size_t line{}, column{};
    // Locations use one-based byte columns. Only diagnostics need an owned line.
    static SourceLocation at(std::string_view path, std::string_view source,
                             std::size_t offset, std::string* excerpt = nullptr);
};

enum class DiagnosticKind {
    Lex,
    Parse,
    Semantic,
    Internal,
};

class DiagnosticError : public std::runtime_error {
public:
    DiagnosticKind kind;
    Span span;
    std::optional<SourceLocation> location;
    std::string excerpt;

    DiagnosticError(
        DiagnosticKind kind,
        std::string message,
        Span span
    )
        : std::runtime_error(std::move(message)),
          kind(kind),
          span(span) {}
};

[[nodiscard]] std::string render_diagnostic(const DiagnosticError& error,
                                            std::string_view input_path, std::string_view source);

}
