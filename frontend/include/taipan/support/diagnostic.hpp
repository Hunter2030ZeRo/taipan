#pragma once

#include <stdexcept>
#include <string>
#include <utility>
#include <optional>

#include "taipan/support/span.hpp"

namespace taipan {
struct SourceLocation { std::string path; std::size_t line{}, column{}; };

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

    DiagnosticError(
        DiagnosticKind kind,
        std::string message,
        Span span
    )
        : std::runtime_error(std::move(message)),
          kind(kind),
          span(span) {}
};

}
