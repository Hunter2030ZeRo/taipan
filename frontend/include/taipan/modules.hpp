#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include "taipan/foreign.hpp"
#include "taipan/support/diagnostic.hpp"

namespace taipan {
struct ModuleSource { std::string identity, text; };
struct ModuleRequest { std::string module, importer; Span span; };
using ModuleResolver = std::function<ModuleSource(const ModuleRequest&)>;
struct ModuleOptions {
    std::string source_path;
    ModuleResolver resolver;
    std::function<Ast(std::string_view)> parse{};
};
struct SourceFile { std::string path, text; std::size_t base{}; };
struct SourceMap {
    std::vector<SourceFile> files;
    SourceLocation locate(Span span) const;
    void annotate(DiagnosticError& error) const;
    bool primary(Span span) const;
};
// Optional standard-library host. Editors can supply unsaved buffers instead.
// An empty resolution records a candidate skipped before the selected module.
// If supplied, the trace must outlive the resolver.
struct ModuleLookup { std::string importer, candidate, resolved; };
// A tool may provide the current text for a canonical candidate, even before its first save.
using ModuleOverlay = std::function<std::optional<std::string>(const std::string&)>;
ModuleResolver file_module_resolver(std::string source_path, std::vector<std::string> search_paths = {},
                                    std::vector<ModuleLookup>* trace = nullptr, ModuleOverlay overlay = {});
Ast resolve_modules(std::string_view source, const ForeignResolver& foreign,
                    const ModuleOptions& options, SourceMap& sources);
}
