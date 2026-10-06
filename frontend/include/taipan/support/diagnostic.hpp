#pragma once

#include <stdexcept>
#include <string>
#include <utility>

#include "taipan/support/span.hpp"

namespace taipan {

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
