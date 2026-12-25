#pragma once

#include "json.hpp"
#include "taipan/frontend.hpp"
#include <map>
#include <set>

namespace fang {
using taipan::Span;
std::string file_path(const std::string& uri);
std::string file_uri(const std::string& path);
Json range(std::string_view text, Span span);
size_t offset(std::string_view text, const Json& position);

struct Document {
    std::string uri, text;
    int version{};
    bool dirty = true, unpublished = true;
    std::set<std::string> dependencies;
    std::map<std::string, std::string> imports;
    bool recovered{};
    std::optional<taipan::FrontendResult> analysis;
    Json diagnostics = array();

    Json query(const std::string& method, const Json& params) const;
};

struct Workspace {
    std::vector<std::string> roots, folders;
    bool versioned_edits = false;
    Json references(const std::string& path, const std::string& method, const Json& params,
                    const std::function<bool()>& cancelled);
    std::map<std::string, Document> documents;
    void invalidate(const std::string& path);
    void analyze(const std::string& path, Document& doc);
};
} // namespace fang
