#include "index.hpp"
#include "taipan/syntax/lexer.hpp"

#include <filesystem>
#include <fstream>

namespace fang {
namespace {
namespace fs = std::filesystem;

bool identifier(const std::string& name) {
    if (name.empty() || name.starts_with("__taipan_")) return false;
    try {
        auto tokens = taipan::Lexer(name).lex();
        return !tokens.empty() && tokens.front().kind == taipan::TokenKind::Identifier &&
               tokens.front().text == name;
    } catch (const taipan::DiagnosticError&) {
        return false;
    }
}

bool inside(const std::string& path, const std::vector<std::string>& roots) {
    for (const auto& root : roots) {
        auto relative = fs::path(path).lexically_relative(root);
        if (!relative.empty() && *relative.begin() != "..") return true;
    }
    return false;
}

std::set<std::string> candidates(const Workspace& workspace, const Target& target,
                                 const std::function<bool()>& cancelled) {
    std::set<std::string> paths{target.path};
    for (const auto& [name, doc] : workspace.documents)
        paths.insert(name);
    for (const auto& folder : workspace.folders) {
        if (fs::path(folder) == fs::path(folder).root_path()) continue;
        std::error_code error;
        fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, error);
        for (; it != fs::recursive_directory_iterator{}; it.increment(error)) {
            if (cancelled()) return {};
            const auto& path = it->path();
            const auto file = path.filename().string();
            if (it->is_directory(error)) {
                if (file.starts_with('.') || file == "build" || file == "node_modules" || file == "target")
                    it.disable_recursion_pending();
            } else if (path.extension() == ".tp" && !it->is_symlink(error) && it->is_regular_file(error))
                paths.insert(path.string());
        }
    }
    return paths;
}

struct Changes {
    std::string text;
    std::vector<Span> edits;
    Index before;
};
using Plan = std::map<std::string, Changes>;

Span shifted(Span span, const Changes& changes, size_t length) {
    Span result = span;
    for (auto edit : changes.edits) {
        if (edit.start > span.start) break;
        if (edit == span)
            result.end = result.start + length;
        else {
            result.start = result.start - (edit.end - edit.start) + length;
            result.end = result.end - (edit.end - edit.start) + length;
        }
    }
    return result;
}

// Resolve the entire proposed edit against a temporary overlay. Even a type-correct
// rename must not capture an existing reference or silently select another symbol.
void validate(const Workspace& workspace, const Plan& plan, const std::string& name,
              const std::function<bool()>& cancelled) {
    Workspace trial;
    trial.roots = workspace.roots;
    for (const auto& [path, doc] : workspace.documents)
        trial.documents[path].text = doc.text;
    for (const auto& [path, file] : plan) {
        auto& text = trial.documents[path].text;
        text = file.text;
        for (auto it = file.edits.rbegin(); it != file.edits.rend(); ++it)
            text.replace(it->start, it->end - it->start, name);
    }
    for (const auto& [path, file] : plan) {
        if (cancelled()) return;
        auto& doc = trial.documents[path];
        trial.analyze(path, doc);
        if (doc.recovered || !doc.analysis)
            throw std::invalid_argument("Rename conflicts with declarations or references in " + path);
        auto after = index_document(doc);
        for (auto [span, occ] : file.before) {
            if (!occ.target.name.end && !occ.builtin) continue;
            auto use = after.find(shifted(span, file, name.size()));
            if (auto found = plan.find(occ.target.path); found != plan.end())
                occ.target.name = shifted(occ.target.name, found->second, name.size());
            if (use == after.end() || use->second.target != occ.target || use->second.builtin != occ.builtin)
                throw std::invalid_argument("Rename would change a reference in " + path);
        }
    }
}
} // namespace

Json Workspace::references(const std::string& path, const std::string& method, const Json& params,
                           const std::function<bool()>& cancelled) {
    auto& source = documents.at(path);
    const auto pos = offset(source.text, params["position"]);
    auto index = index_document(source);
    auto selected = index.lower_bound({pos, 0});
    if ((selected == index.end() || selected->first.start != pos) && selected != index.begin()) --selected;
    bool rename = method == "textDocument/rename";
    bool prepare = method == "textDocument/prepareRename";
    if (selected == index.end() || selected->first.start > pos || selected->first.end < pos ||
        !selected->second.target.name.end) {
        if (rename) throw std::invalid_argument("Not a resolved Taipan symbol");
        return prepare ? Json() : array();
    }
    const auto symbol = selected->second;
    const auto target = symbol.target;
    const auto spelling = source.text.substr(selected->first.start, selected->first.end - selected->first.start);
    const bool local = symbol.local() || (symbol.alias && (prepare || rename));
    if (rename || prepare) {
        if (source.recovered || (spelling == "main" && symbol.role == Function) || spelling == "self" ||
            (!local && target.path != path && !documents.contains(target.path) && !inside(target.path, folders))) {
            if (prepare) return Json();
            throw std::invalid_argument("Cannot rename an external, reserved or unresolved declaration");
        }
        if (prepare) return obj({{"range", range(source.text, selected->first)}, {"placeholder", spelling}});
    }
    const auto name = rename ? params["newName"].text() : "";
    if (rename && !identifier(name)) throw std::invalid_argument("Expected a non-keyword Taipan identifier");
    const bool declarations = params["context"]["includeDeclaration"].yes();
    Json locations = array();
    Plan plan;
    auto files = local ? std::set<std::string>{path} : candidates(*this, target, cancelled);
    for (const auto& file : files) {
        if (cancelled()) return Json();
        Document disk;
        auto it = documents.find(file);
        Document& doc = it == documents.end() ? disk : it->second;
        if (&doc == &disk) {
            std::ifstream input(file, std::ios::binary);
            if (!input) {
                if (rename) throw std::invalid_argument("Cannot read " + file);
                continue;
            }
            doc.text.assign(std::istreambuf_iterator<char>(input), {});
            doc.uri = file_uri(file);
        }
        if (file != path && file != target.path && !doc.text.contains(spelling) && !symbol.alias) continue;
        analyze(file, doc);
        if (rename && doc.recovered && (file == target.path || doc.dependencies.contains(target.path)))
            throw std::invalid_argument("Fix errors before renaming in " + file);
        if (!doc.analysis) continue;
        auto occurrences = file == path ? index : index_document(doc);
        std::vector<Span> edits;
        for (const auto& [span, occ] : occurrences) {
            if (occ.target != target) continue;
            if (!rename) {
                if (declarations || !occ.declaration)
                    locations.add(obj({{"uri", doc.uri}, {"range", range(doc.text, span)}}));
            } else if (occ.alias == symbol.alias && doc.text.substr(span.start, span.end - span.start) == spelling)
                edits.push_back(span);
        }
        if (!edits.empty()) plan.emplace(file, Changes{doc.text, std::move(edits), std::move(occurrences)});
    }
    if (!rename) return locations;
    if (plan.empty() || (!symbol.alias && !plan.contains(target.path)))
        throw std::invalid_argument("Cannot edit the original declaration");
    validate(*this, plan, name, cancelled);
    Json changes = versioned_edits ? array() : obj({});
    for (const auto& [file, entry] : plan) {
        auto it = documents.find(file);
        auto uri = it == documents.end() ? file_uri(file) : it->second.uri;
        Json edits = array();
        for (auto span : entry.edits)
            edits.add(obj({{"range", range(entry.text, span)}, {"newText", name}}));
        if (versioned_edits) {
            auto version = it == documents.end() ? Json() : Json(it->second.version);
            changes.add(obj({{"textDocument", obj({{"uri", uri}, {"version", version}})}, {"edits", edits}}));
        } else
            changes.put(uri, edits);
    }
    return obj({{versioned_edits ? "documentChanges" : "changes", changes}});
}
} // namespace fang
