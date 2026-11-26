#include "taipan/imports.hpp"
#include "taipan/support/diagnostic.hpp"
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <sstream>
#include <system_error>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

extern char** environ;

namespace taipan {
namespace {
std::string configured(const char* name, const char* fallback) {
    const auto* value = std::getenv(name);
    return value && *value ? value : fallback;
}
void run(std::vector<std::string> arguments, const std::filesystem::path& output = {}) {
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);
    pid_t child;
    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) throw std::system_error(error, std::generic_category(), "cannot prepare foreign process");
    if (!output.empty()) error = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (!error) error = posix_spawnp(&child, argv.front(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (error) throw std::system_error(error, std::generic_category(), "cannot start " + arguments.front());
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "cannot wait for foreign tool");
    if (!WIFEXITED(status) || WEXITSTATUS(status)) throw std::runtime_error("foreign tool failed: " + arguments.front());
}
std::string absolute_tool(const std::string& program) {
    if (program.find('/') != std::string::npos) return std::filesystem::canonical(program).string();
    const auto* paths = std::getenv("PATH");
    std::istringstream directories(paths ? paths : "");
    for (std::string directory; std::getline(directories, directory, ':');) {
        const auto candidate = std::filesystem::path(directory.empty() ? "." : directory) / program;
        if (access(candidate.c_str(), X_OK) == 0) return std::filesystem::canonical(candidate).string();
    }
    throw std::runtime_error("cannot locate foreign tool: " + program);
}
}

ImportSession::ImportSession(ImportOptions options) : options_(std::move(options)) {}
ImportSession::~ImportSession() {
    std::error_code ignored;
    if (!temporary_.empty()) std::filesystem::remove_all(temporary_, ignored);
}
ForeignResolver ImportSession::resolver() { return [this](const AstImport& source) { return load(source); }; }

ForeignModule ImportSession::load(const AstImport& source) {
    try {
        if (source.header.empty() || source.header.find_first_of("\n\r\0", 0, 3) != std::string::npos)
            throw std::runtime_error("header path must be nonempty and contain no NUL or newline");
        if (temporary_.empty()) {
            auto pattern = (std::filesystem::temp_directory_path() / "taipan-import-XXXXXX").string();
            if (!mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category(), "cannot create import directory");
            temporary_ = pattern;
        }
        const auto prefix = "__taipan_ffi_" + std::to_string(bridges_.size()) + "_";
        const bool cpp = source.language == "cpp";
        cpp_ |= cpp;
        const auto unit = temporary_ / (prefix + (cpp ? ".cpp" : ".c"));
        const auto bridge = temporary_ / (prefix + "bridge" + (cpp ? ".cpp" : ".c"));
        const auto manifest = temporary_ / (prefix + ".manifest");
        {
            std::ofstream file(unit);
            file << "#include " << std::quoted(source.header) << '\n';
            if (!file) throw std::runtime_error("cannot write header translation unit");
        }
        const auto importer = absolute_tool(configured("TAIPAN_INTEROP", TAIPAN_INTEROP_DEFAULT));
        const auto clang = absolute_tool(configured("TAIPAN_CLANG", TAIPAN_CLANG_DEFAULT));
        const auto resource_file = temporary_ / "clang-resource.txt";
        run({clang, "-print-resource-dir"}, resource_file);
        std::ifstream resource_input(resource_file);
        std::string resource;
        std::getline(resource_input, resource);
        if (resource.empty()) throw std::runtime_error("Clang did not report its builtin header directory");
        inputs_.insert(inputs_.end(), {importer, clang});
        std::vector<std::string> arguments{importer, unit.string(), bridge.string(), manifest.string(), prefix, cpp ? "cpp" : "c", "--"};
        arguments.push_back("-resource-dir=" + resource);
        const auto origin = source.source_path.empty() ? options_.source_path : std::filesystem::path(source.source_path);
        const auto parent = origin.empty() ? std::filesystem::current_path() : std::filesystem::absolute(origin).parent_path();
        arguments.push_back("-I" + parent.string());
        for (const auto& path : options_.includes) arguments.push_back("-I" + path);
        for (const auto& define : options_.defines) arguments.push_back("-D" + define);
        run(std::move(arguments));
        std::ifstream file(manifest);
        std::string tag;
        unsigned version;
        file >> tag >> version;
        if (tag != "TAIPAN-IMPORT" || version != 2) throw std::runtime_error("unsupported foreign manifest");
        ForeignModule result;
        bool complete = false;
        while (file >> tag) {
            if (tag == "end") { complete = true; break; }
            if (tag == "file") {
                std::string path; file >> std::quoted(path);
                if (!std::filesystem::path(path).is_absolute()) throw std::runtime_error("relative foreign dependency");
                inputs_.push_back(std::move(path));
            } else if (tag == "type") {
                ForeignAlias type;
                file >> std::quoted(type.name) >> std::quoted(type.type) >> std::quoted(type.identity);
                result.types.push_back(std::move(type));
            } else if (tag == "unsupported") {
                ForeignUnsupported declaration;
                file >> std::quoted(declaration.name) >> std::quoted(declaration.reason);
                result.unsupported.push_back(std::move(declaration));
            } else if (tag == "constant") {
                ForeignConstant constant;
                file >> std::quoted(constant.name) >> std::quoted(constant.text);
                result.constants.push_back(std::move(constant));
            } else if (tag == "function") {
                ForeignFunction function;
                std::size_t count;
                file >> std::quoted(function.name) >> std::quoted(function.symbol) >> std::quoted(function.result) >> count;
                if (!file || count > 1024) throw std::runtime_error("invalid foreign parameter count");
                for (std::size_t i = 0; i < count; ++i) {
                    ForeignParameter parameter;
                    file >> std::quoted(parameter.type) >> parameter.c_string;
                    function.parameters.push_back(std::move(parameter));
                }
                result.functions.push_back(std::move(function));
            } else throw std::runtime_error("unknown foreign manifest entry: " + tag);
            if (!file) throw std::runtime_error("malformed foreign manifest");
        }
        if (!complete) throw std::runtime_error("incomplete foreign manifest");
        bridges_.push_back({bridge, parent, cpp});
        return result;
    } catch (const std::exception& error) {
        throw DiagnosticError(DiagnosticKind::Semantic, "cannot import " + source.header + ": " + error.what(), source.span);
    }
}

std::vector<std::string> ImportSession::compile_bridges() {
    std::vector<std::string> result;
    for (const auto& [source, parent, cpp] : bridges_) {
        const auto output = source.string() + ".bc";
        std::vector<std::string> arguments{configured("TAIPAN_CLANG", TAIPAN_CLANG_DEFAULT), "-x", cpp ? "c++" : "c", cpp ? "-std=c++20" : "-std=c17",
            "-fPIC", "-O1", "-emit-llvm", "-c", source.string(), "-o", output};
        arguments.push_back("-I" + parent.string());
        for (const auto& path : options_.includes) arguments.push_back("-I" + path);
        for (const auto& define : options_.defines) arguments.push_back("-D" + define);
        run(std::move(arguments));
        result.push_back(output);
    }
    return result;
}
}
