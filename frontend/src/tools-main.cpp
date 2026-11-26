#include "taipan/tools.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <filesystem>
#ifdef TAIPAN_IMPORT_HOST
#include "taipan/imports.hpp"
#endif

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: taipan-tools <fmt|lint|tests> source.tp [--module-path DIR] [-I DIR] [-D NAME=VALUE]\n";
        return 2;
    }
    const std::string mode = argv[1];
    if (mode != "fmt" && mode != "lint" && mode != "tests") {
        std::cerr << "unknown frontend tool: " << mode << '\n'; return 2;
    }
    std::ifstream input(argv[2], std::ios::binary);
    if (!input) { std::cerr << "cannot open source: " << argv[2] << '\n'; return 2; }
    const std::string source((std::istreambuf_iterator<char>(input)), {});
    auto location = [&](taipan::Span span, const std::optional<taipan::SourceLocation>& origin = {}) {
        if (origin && !origin->path.empty() && origin->path != "<memory>") {
            std::cerr << origin->path << ':' << origin->line << ':' << origin->column;
            return;
        }
        const auto offset = std::min(span.start, source.size());
        const auto line = 1 + std::count(source.begin(), source.begin() + offset, '\n');
        const auto newline = offset ? source.rfind('\n', offset - 1) : std::string::npos;
        std::cerr << argv[2] << ':' << line << ':' << offset - (newline == std::string::npos ? 0 : newline + 1) + 1;
    };
    try {
        taipan::ForeignResolver resolver;
        std::vector<std::string> module_paths;
#ifdef TAIPAN_IMPORT_HOST
        taipan::ImportOptions options;
        options.source_path = argv[2];
#endif
        for (int i = 3; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--module-path" && i + 1 < argc) module_paths.push_back(argv[++i]);
#ifdef TAIPAN_IMPORT_HOST
            else if ((argument == "-I" || argument == "-D") && i + 1 < argc)
                (argument == "-I" ? options.includes : options.defines).push_back(argv[++i]);
#endif
            else throw std::runtime_error("invalid frontend import option: " + argument);
        }
#ifdef TAIPAN_IMPORT_HOST
        taipan::ImportSession imports(options);
        resolver = imports.resolver();
#endif
        const auto path = std::filesystem::weakly_canonical(argv[2]).string();
        const taipan::ModuleOptions modules{path, taipan::file_module_resolver(path, module_paths)};
        if (mode == "fmt") std::cout << taipan::format_source(source);
        else if (mode == "lint") {
            for (const auto& warning : taipan::lint_source(source, resolver, modules)) {
                location(warning.span, warning.location);
                std::cerr << ": warning[" << warning.code << "]: " << warning.message << '\n';
            }
        } else {
            const auto tests = taipan::discover_tests(source, resolver, modules);
            std::cout << "{\"version\":1,\"tests\":[";
            for (std::size_t i = 0; i < tests.size(); ++i) {
                if (i) std::cout << ',';
                std::cout << "{\"name\":\"" << tests[i].name << "\",\"offset\":" << tests[i].span.start << '}';
            }
            std::cout << "]}\n";
        }
        return 0;
    } catch (const taipan::DiagnosticError& error) {
        location(error.span, error.location); std::cerr << ": " << error.what() << '\n'; return 1;
    } catch (const std::exception& error) {
        std::cerr << "frontend tool error: " << error.what() << '\n'; return 1;
    }
}
