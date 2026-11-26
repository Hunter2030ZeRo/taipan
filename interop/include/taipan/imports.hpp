#pragma once

#include <filesystem>
#include <vector>
#include "taipan/foreign.hpp"

namespace taipan {
struct ImportOptions {
    std::filesystem::path source_path;
    std::vector<std::string> includes, defines;
};

// One session owns temporary manifests, generated bridges and bitcode.
struct ImportSession {
    explicit ImportSession(ImportOptions options = {});
    ~ImportSession();
    ImportSession(const ImportSession&) = delete;
    ImportSession& operator=(const ImportSession&) = delete;
    ForeignResolver resolver();
    std::vector<std::string> compile_bridges();
    const std::vector<std::string>& inputs() const { return inputs_; }
    bool uses_cpp() const { return cpp_; }
private:
    ForeignModule load(const AstImport& source);
    ImportOptions options_;
    std::filesystem::path temporary_;
    struct Bridge { std::filesystem::path path, parent; bool cpp; };
    std::vector<Bridge> bridges_;
    std::vector<std::string> inputs_;
    bool cpp_{};
};
}
