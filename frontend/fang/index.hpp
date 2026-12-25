#pragma once

#include "document.hpp"

namespace fang {
// Neither SymbolId nor a module's base offset is stable across analysis roots.
// Identify a declaration by its canonical source file and file-relative name span.
struct Target {
    std::string path;
    Span name;
    auto operator<=>(const Target&) const = default;
};

enum Role {
    Variable,
    Parameter,
    Function,
    Method,
    Structure,
    Field,
    Enum,
    Interface,
    TypeName,
    Decorator,
    Namespace,
    EnumMember
};
struct Occurrence {
    Target target;
    Role role;
    bool declaration = false;
    bool write = false;
    bool builtin = false;
    bool alias = false;
    bool local() const { return role == Variable || role == Parameter || role == Namespace; }
};
using Index = std::map<Span, Occurrence>;
Index index_document(const Document& doc);
Json legend();
Json semantic_tokens(const Document& doc);
Json lenses(const Document& doc);
} // namespace fang
