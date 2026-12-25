#include "index.hpp"
#include "taipan/syntax/lexer.hpp"

#include <algorithm>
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

std::set<Target> MethodLinks::related(const Target& target) const {
    std::set<Target> result{target};
    std::vector<Target> pending{target};
    while (!pending.empty()) {
        auto node = pending.back();
        pending.pop_back();
        auto it = edges.find(node);
        if (it == edges.end()) continue;
        for (const auto& neighbor : it->second)
            if (result.insert(neighbor).second) pending.push_back(neighbor);
    }
    return result;
}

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
    const auto name = rename ? params["newName"].text() : "";
    MethodLinks methods;
    if (symbol.role == Method) methods.collect(source, spelling, name);
    if (rename || prepare) {
        const bool fixed = std::ranges::any_of(methods.related(target),
                                               [&](const auto& member) { return methods.fixed.contains(member); });
        if (source.recovered || fixed || (spelling == "main" && symbol.role == Function) || spelling == "self" ||
            (!local && target.path != path && !documents.contains(target.path) && !inside(target.path, folders))) {
            if (prepare) return Json();
            throw std::invalid_argument("Cannot rename an external, reserved or unresolved declaration");
        }
        if (prepare) return obj({{"range", range(source.text, selected->first)}, {"placeholder", spelling}});
    }
    if (rename && !identifier(name)) throw std::invalid_argument("Expected a non-keyword Taipan identifier");
    const bool declarations = params["context"]["includeDeclaration"].yes();
    Json locations = array();
    // A later module can link two methods seen earlier. Collect the
    // workspace relations before deciding which occurrences belong together.
    Plan matches;
    std::map<std::string, std::set<std::string>> incomplete;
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
        if (rename && doc.recovered) incomplete.emplace(file, doc.dependencies);
        if (!doc.analysis) continue;
        if (symbol.role == Method && file != path) methods.collect(doc, spelling, name);
        auto occurrences = file == path ? std::move(index) : index_document(doc);
        const auto relevant = [&](const auto& item) {
            const auto& [span, occ] = item;
            if (occ.target == target) return true;
            return symbol.role == Method && occ.role == Method &&
                   doc.text.compare(span.start, span.end - span.start, spelling) == 0;
        };
        if (std::ranges::any_of(occurrences, relevant))
            matches.emplace(file, Changes{doc.text, {}, std::move(occurrences)});
    }

    const auto targets = methods.related(target);
    Plan plan;
    for (auto& [file, entry] : matches) {
        if (cancelled()) return Json();
        const auto uri = documents.contains(file) ? documents.at(file).uri : file_uri(file);
        for (const auto& [span, occ] : entry.before) {
            if (!targets.contains(occ.target)) continue;
            if (!rename) {
                if (declarations || !occ.declaration)
                    locations.add(obj({{"uri", uri}, {"range", range(entry.text, span)}}));
            } else if (occ.alias == symbol.alias &&
                       entry.text.compare(span.start, span.end - span.start, spelling) == 0)
                entry.edits.push_back(span);
        }
        if (!entry.edits.empty()) plan.emplace(file, std::move(entry));
    }
    if (!rename) return locations;
    if (plan.empty()) throw std::invalid_argument("Cannot edit the original declaration");
    for (const auto& member : targets) {
        if (methods.fixed.contains(member))
            throw std::invalid_argument("Cannot rename a fixed protocol method or introduce a duplicate method");
        if (!symbol.alias &&
            (!plan.contains(member.path) || !std::ranges::binary_search(plan.at(member.path).edits, member.name)))
            throw std::invalid_argument("Cannot edit all declarations for " + spelling);
        for (const auto& [file, dependencies] : incomplete)
            if (file == member.path || plan.contains(file) || dependencies.contains(member.path))
                throw std::invalid_argument("Fix errors before renaming in " + file);
    }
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
