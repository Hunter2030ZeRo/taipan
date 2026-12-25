#include "document.hpp"
#include "taipan/tools.hpp"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <filesystem>

namespace fang {
namespace fs = std::filesystem;
using namespace taipan;

std::string file_path(const std::string& uri) {
    if (!uri.starts_with("file:///")) throw std::invalid_argument("expected a local file URI");
    std::string path;
    for (size_t i = 7; i < uri.size(); ++i) {
        if (uri[i] == '%') {
            unsigned c = 0;
            if (i + 2 >= uri.size() ||
                std::from_chars(uri.data() + i + 1, uri.data() + i + 3, c, 16).ptr != uri.data() + i + 3)
                throw std::invalid_argument("bad URI escape");
            path += char(c);
            i += 2;
        } else
            path += uri[i];
    }
    if (path.contains('\0')) throw std::invalid_argument("invalid path");
    return fs::weakly_canonical(path).string();
}

std::string file_uri(const std::string& path) {
    std::string uri = "file://";
    constexpr auto hex = "0123456789ABCDEF";
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
            uri += c;
        else {
            uri += '%';
            uri += hex[c >> 4];
            uri += hex[c & 15];
        }
    }
    return uri;
}

// Source spans are UTF-8 bytes. LSP positions count UTF-16 code units.
static int units(unsigned char c) {
    return c >= 0xf0 ? 2 : (c & 0xc0) == 0x80 ? 0 : 1;
}

static Json position(std::string_view text, size_t byte) {
    int line = 0, column = 0;
    for (unsigned char c : text.substr(0, byte)) {
        if (c == '\n') {
            ++line;
            column = 0;
        } else if (c != '\r')
            column += units(c);
    }
    return obj({{"line", line}, {"character", column}});
}

Json range(std::string_view text, Span span) {
    return obj({{"start", position(text, span.start)}, {"end", position(text, span.end)}});
}

size_t offset(std::string_view text, const Json& pos) {
    int line = pos["line"].number(), column = pos["character"].number();
    if (line < 0 || column < 0) throw std::invalid_argument("negative position");
    size_t byte = 0;
    while (line-- > 0) {
        byte = text.find('\n', byte);
        if (byte == std::string_view::npos) return text.size();
        ++byte;
    }
    while (byte < text.size() && text[byte] != '\n' && text[byte] != '\r') {
        int n = units(text[byte]);
        if (n > column) break;
        column -= n;
        ++byte;
    }
    return byte;
}

void Workspace::invalidate(const std::string& path) {
    for (auto& [name, doc] : documents)
        if (name == path || doc.dependencies.contains(path)) doc.dirty = true;
}

void Workspace::analyze(const std::string& path, Document& doc) {
    if (!doc.dirty) return;
    doc.dirty = false;
    doc.unpublished = true;
    doc.analysis.reset();
    doc.dependencies.clear();
    doc.imports.clear();
    doc.recovered = false;
    doc.diagnostics = array();
    std::vector<ModuleLookup> trace;
    ModuleOptions modules{
        path, file_module_resolver(path, roots, &trace, [&](const std::string& name) -> std::optional<std::string> {
            if (auto it = documents.find(name); it != documents.end()) return it->second.text;
            return {};
        })};
    modules.resolver = [&, resolve = std::move(modules.resolver)](const ModuleRequest& request) {
        auto source = resolve(request);
        if (request.importer == path) doc.imports[request.module] = source.identity;
        return source;
    };
    auto diagnostic = [&](Span span, int severity, std::string code, std::string message) {
        doc.diagnostics.add(obj({{"range", range(doc.text, span)},
                                 {"severity", severity},
                                 {"source", "taipan-fang"},
                                 {"code", code},
                                 {"message", message}}));
    };
    try {
        doc.analysis = analyze_source(doc.text, {}, modules);
        for (auto& lint : lint_frontend(*doc.analysis))
            diagnostic(lint.span, 2, lint.code, lint.message);
    } catch (const DiagnosticError& e) {
        doc.recovered = true;
        if (e.location && !e.location->path.empty() && e.location->path != path) {
            const auto& loc = *e.location;
            diagnostic({}, 1, "import",
                       loc.path + ":" + std::to_string(loc.line) + ":" + std::to_string(loc.column) + ": " +
                           e.what());
        } else {
            diagnostic(e.span, 1,
                       e.kind == DiagnosticKind::Lex     ? "lex"
                       : e.kind == DiagnosticKind::Parse ? "parse"
                                                         : "semantic",
                       e.what());
            // An unfinished statement must not invalidate navigation in the rest
            // of the file. Preserve byte offsets and never lint the repaired copy.
            auto copy = doc.text;
            auto at = std::min(e.span.start, copy.size());
            if (at == copy.size())
                while (at && std::isspace(static_cast<unsigned char>(copy[at - 1])))
                    --at;
            auto start = at ? copy.rfind('\n', at - 1) + 1 : 0;
            auto end = std::min(copy.find('\n', at), copy.size());
            std::fill(copy.begin() + start, copy.begin() + end, ' ');
            try {
                doc.analysis = analyze_source(copy, {}, modules);
            } catch (const DiagnosticError&) {
            }
        }
    }
    for (const auto& entry : trace) {
        std::error_code ec;
        auto candidate = fs::weakly_canonical(entry.candidate, ec);
        if (!ec) doc.dependencies.insert(candidate.string());
        if (!entry.resolved.empty()) doc.dependencies.insert(entry.resolved);
    }
}
} // namespace fang
