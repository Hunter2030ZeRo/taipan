#include "driver/driver.hpp"
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
std::size_t count(std::string_view source, std::string_view text) {
    std::size_t result = 0, offset = 0;
    while ((offset = source.find(text, offset)) != std::string_view::npos) { ++result; offset += text.size(); }
    return result;
}
std::string_view body(const std::string& ir, std::string_view name) {
    const auto symbol = ir.find(" @" + std::string(name) + "(");
    if (symbol == std::string::npos) throw std::runtime_error("missing function in emitted IR");
    const auto begin = ir.rfind("define ", symbol), end = ir.find("\n}", symbol);
    return std::string_view(ir).substr(begin, end + 2 - begin);
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("copy fixture path required");
        std::ifstream input(argv[1]);
        if (!input) throw std::runtime_error("cannot read copy fixture");
        std::ostringstream contents;
        contents << input.rdbuf();
        const auto ir = taipan::compile(contents.str(), taipan::OutputKind::Llvm);
        for (const auto [name, expected] : {std::pair{"shared", 1U}, {"parameter", 1U}, {"updated", 2U}, {"branches", 1U}}) {
            if (count(body(ir, name), "store [4 x i32]") != expected)
                throw std::runtime_error(std::string(name) + ": aggregate materialization count regressed");
            if (count(body(ir, name), "slice.backing"))
                throw std::runtime_error(std::string(name) + ": redundant per-view snapshot survived");
        }
        const auto report = taipan::compile(contents.str(), taipan::OutputKind::Memory);
        if (report.find("version-backed views=3; backing groups=1; isolated views=0") == std::string::npos)
            throw std::runtime_error("backing version sharing not explained");
        const auto duplicate = taipan::compile("def f() -> i32:\n    a: Array[i32, 2] = [1, 2]\n    b: Array[i32, 2] = [1, 2]\n    s: auto = a[:]\n    t: auto = b[:]\n    return s[0] + t[0]\n", taipan::OutputKind::Llvm);
        if (count(duplicate, "private constant [2 x i32]") != 1)
            throw std::runtime_error("identical immutable constant backing was duplicated");
        std::cout << "aggregate stores shared=1, parameter=1, updated=2, branches=1; alias/branch version sharing, update storage reuse and constant deduplication passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
