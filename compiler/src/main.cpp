#include <charconv>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>
#include "driver/driver.hpp"
#include "taipan/support/diagnostic.hpp"

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--list-targets") {
        for (const auto name : taipan::supported_targets()) std::cout << name << '\n';
        return 0;
    }
    taipan::OutputKind output = taipan::OutputKind::Executable;
    std::string input_path;
    std::string output_path;
    std::string test, verify_function, verification_json;
    taipan::CompileOptions options;
    bool build_inputs = false;
    bool verify_requested = false;
    unsigned output_modes = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") {
            std::cout << "usage: taipanc [--verify[=name] | --verify-json[=name] | --check | --emit-llvm | --emit-object | --emit-executable | --explain-memory] source.tp [-o output] [--test name]\n";
            std::cout << "default: executable output beside source, using its name without the extension\n";
            std::cout << "--build-inputs: report native link and compiler library inputs as JSON\n";
            std::cout << "--explain-memory=json: emit a versioned libmemprove report with source locations\n";
            std::cout << "foreign options: -I DIR -D NAME[=VALUE] -L DIR -l NAME --link-object FILE\n";
            std::cout << "--module-path DIR: additional Taipan source module search root\n";
            std::cout << "--target NAME: select a code generation and link target (default: native)\n";
            std::cout << "--list-targets: show available targets in this build\n";
            std::cout << "--threads N|auto: maximum compiler/linker threads; small inputs stay serial\n";
            std::cout << "--lto thin|off: ThinLTO bitcode object and executable linking (default: off)\n";
            std::cout << "--incremental | --no-incremental: enable or bypass incremental executable builds (default: auto)\n";
            std::cout << "--time-report: print stage times and selected parallelism as JSON on stderr\n";
            return 0;
        }
        if (argument == "--target" || argument.starts_with("--target=")) {
            options.target = argument.starts_with("--target=") ? argument.substr(9) : i + 1 < argc ? std::string(argv[++i]) : std::string{};
            if (options.target.empty() || options.target.front() == '-') {
                std::cerr << "--target requires a name from --list-targets\n";
                return 2;
            }
        }
        else if (argument == "--threads" || argument.starts_with("--threads=")) {
            const auto value = argument.starts_with("--threads=") ? argument.substr(10) : i + 1 < argc ? std::string(argv[++i]) : std::string{};
            if (value == "auto") options.threads = 0;
            else {
                unsigned count = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), count);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || count < 1 || count > 256) {
                    std::cerr << "--threads requires auto or an integer from 1 to 256\n"; return 2;
                }
                options.threads = count;
            }
        }
        else if (argument == "--lto" || argument.starts_with("--lto=")) {
            const auto value = argument.starts_with("--lto=") ? argument.substr(6) : i + 1 < argc ? std::string(argv[++i]) : std::string{};
            if (value != "thin" && value != "off") { std::cerr << "--lto requires thin or off\n"; return 2; }
            options.thin_lto = value == "thin";
        }
        else if (argument == "--incremental" || argument == "--no-incremental")
            options.incremental = argument == "--incremental";
        else if (argument == "--time-report") options.time_report = true;
        else if (argument == "--verify" || argument.starts_with("--verify=") ||
                 argument == "--verify-json" || argument.starts_with("--verify-json=")) {
            ++output_modes;
            verify_requested = true;
            output = taipan::OutputKind::Verify;
            if (argument.starts_with("--verify-json")) options.verification_json = &verification_json;
            if (auto equals = argument.find('='); equals != std::string::npos) {
                verify_function = argument.substr(equals + 1);
                if (verify_function.empty()) { std::cerr << "expected contract function name\n"; return 2; }
            }
        }
        else if (argument == "--check") { ++output_modes; output = taipan::OutputKind::Check; }
        else if (argument == "--build-inputs") { ++output_modes; build_inputs = true; output = taipan::OutputKind::Check; }
        else if (argument == "--emit-llvm") { ++output_modes; output = taipan::OutputKind::Llvm; }
        else if (argument == "--emit-object") { ++output_modes; output = taipan::OutputKind::Object; }
        else if (argument == "--emit-executable") { ++output_modes; output = taipan::OutputKind::Executable; }
        else if (argument == "--explain-memory") { ++output_modes; output = taipan::OutputKind::Memory; }
        else if (argument == "--explain-memory=json") { ++output_modes; output = taipan::OutputKind::MemoryJson; }
        else if (argument == "-o" && i + 1 < argc) output_path = argv[++i];
        else if (argument == "--module-path" && i + 1 < argc) options.module_paths.push_back(argv[++i]);
        else if ((argument == "-I" || argument == "-D" || argument == "-L" || argument == "-l" || argument == "--link-object") && i + 1 < argc) {
            auto& values = argument == "-I" ? options.includes : argument == "-D" ? options.defines
                : argument == "-L" ? options.library_paths : argument == "-l" ? options.libraries : options.objects;
            values.push_back(argv[++i]);
        }
        else if (argument.size() > 2 && argument[0] == '-' && (argument[1] == 'I' || argument[1] == 'D' || argument[1] == 'L' || argument[1] == 'l')) {
            auto& values = argument[1] == 'I' ? options.includes : argument[1] == 'D' ? options.defines
                : argument[1] == 'L' ? options.library_paths : options.libraries;
            values.push_back(argument.substr(2));
        }
        else if (argument == "--test" && i + 1 < argc) {
            test = argv[++i];
            if (test.empty()) { std::cerr << "expected test name\n"; return 2; }
        }
        else if (!argument.empty() && argument[0] != '-' && input_path.empty()) input_path = argument;
        else { std::cerr << "invalid argument: " << argument << '\n'; return 2; }
    }
    if (verify_requested && output_modes != 1) {
        std::cerr << "--verify cannot be combined with another output mode\n";
        return 2;
    }
    if (input_path.empty()) {
        if (build_inputs && output_path.empty() && test.empty()) {
            try {
                std::cout << taipan::native_build_inputs({}, options);
                return 0;
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                return 1;
            }
        }
        std::cerr << "expected source file; use --help\n";
        return 2;
    }
    if (!test.empty() && output != taipan::OutputKind::Executable) {
        std::cerr << "--test requires executable output\n"; return 2;
    }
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
    if (!output_path.empty() && output == taipan::OutputKind::Verify) {
        std::cerr << "--verify does not produce an output file\n"; return 2;
    }
    if (!output_path.empty() && output == taipan::OutputKind::Check) {
        std::cerr << "--check does not produce an output file\n";
        return 2;
    }
    std::ifstream input(input_path, std::ios::binary);
    if (!input) { std::cerr << "cannot open source: " << input_path << '\n'; return 2; }
    const std::string source((std::istreambuf_iterator<char>(input)), {});
    options.source_path = input_path;
    options.output_path = output_path;
    try {
        if (build_inputs) { std::cout << taipan::native_build_inputs(source, options); return 0; }
        if (output == taipan::OutputKind::Executable) {
            const auto result = taipan::build_executable(
                source, output_path, taipan::target_elf_link_config(options), test, options);
            if (!result.canRunAgain) {
                std::cerr << "linker cannot be called again; terminating\n";
                return result.retCode ? result.retCode : 1;
            }
            return result.retCode;
        }
        const auto result = taipan::compile(source, output, verify_function, options);
        if (output == taipan::OutputKind::Verify && result.empty()) {
            std::cerr << "no matching contracts found\n";
            return 3;
        }
        if (options.verification_json) std::cout << verification_json << '\n';
        else if (output_path.empty()) std::cout << result;
        else {
            std::ofstream file(output_path, std::ios::binary);
            file << result;
            if (!file) { std::cerr << "cannot write output: " << output_path << '\n'; return 2; }
        }
        return 0;
    } catch (const taipan::DiagnosticError& error) {
        if (!verification_json.empty()) std::cout << verification_json << '\n';
        else std::cerr << taipan::render_diagnostic(error, input_path, source);
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "internal compiler error: " << error.what() << '\n';
        return 1;
    }
}
