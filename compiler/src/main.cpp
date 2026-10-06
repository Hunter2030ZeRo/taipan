#include <algorithm>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include "driver/driver.hpp"
#include "taipan/support/diagnostic.hpp"

int main(int argc, char** argv) {
    taipan::OutputKind output = taipan::OutputKind::Executable;
    std::string input_path;
    std::string output_path;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") {
            std::cout << "usage: taipanc [--check | --emit-llvm | --emit-object | --emit-executable | --explain-memory] source.tp [-o output]\n";
            std::cout << "default: executable output beside source, using its name without the extension\n";
            return 0;
        }
        if (argument == "--check") output = taipan::OutputKind::Check;
        else if (argument == "--emit-llvm") output = taipan::OutputKind::Llvm;
        else if (argument == "--emit-object") output = taipan::OutputKind::Object;
        else if (argument == "--emit-executable") output = taipan::OutputKind::Executable;
        else if (argument == "--explain-memory") output = taipan::OutputKind::Memory;
        else if (argument == "-o" && i + 1 < argc) output_path = argv[++i];
        else if (!argument.empty() && argument[0] != '-' && input_path.empty()) input_path = argument;
        else { std::cerr << "invalid argument: " << argument << '\n'; return 2; }
    }
    if (input_path.empty()) { std::cerr << "expected source file; use --help\n"; return 2; }
    if (output == taipan::OutputKind::Executable && output_path.empty()) {
        auto path = std::filesystem::path(input_path);
        path.replace_extension();
        output_path = path.string();
    }
    if (output == taipan::OutputKind::Object && output_path.empty()) {
        std::cerr << "--emit-object requires -o\n";
        return 2;
    }
    std::error_code path_error;
    if (!output_path.empty() && std::filesystem::equivalent(input_path, output_path, path_error)) {
        std::cerr << "output must not overwrite source\n";
        return 2;
    }
    if (!output_path.empty() && output == taipan::OutputKind::Check) {
        std::cerr << "--check does not produce an output file\n";
        return 2;
    }
    std::ifstream input(input_path, std::ios::binary);
    if (!input) { std::cerr << "cannot open source: " << input_path << '\n'; return 2; }
    const std::string source((std::istreambuf_iterator<char>(input)), {});
    try {
        if (output == taipan::OutputKind::Executable) {
            const auto result = taipan::build_executable(
                source, output_path, taipan::native_elf_link_config());
            if (!result.canRunAgain) {
                std::cerr << "linker cannot be called again; terminating\n";
                return result.retCode ? result.retCode : 1;
            }
            return result.retCode;
        }
        const auto result = taipan::compile(source, output);
        if (output_path.empty()) std::cout << result;
        else {
            std::ofstream file(output_path, std::ios::binary);
            file << result;
            if (!file) { std::cerr << "cannot write output: " << output_path << '\n'; return 2; }
        }
        return 0;
    } catch (const taipan::DiagnosticError& error) {
        const auto offset = std::min(error.span.start, source.size());
        const auto line = 1 + std::count(source.begin(), source.begin() + offset, '\n');
        const auto newline = offset ? source.rfind('\n', offset - 1) : std::string::npos;
        const auto column = offset - (newline == std::string::npos ? 0 : newline + 1) + 1;
        std::cerr << input_path << ':' << line << ':' << column << ": " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "internal compiler error: " << error.what() << '\n';
        return 1;
    }
}
