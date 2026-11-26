#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void reject(const std::string& expression, const char* message) {
    try { (void)taipan::analyze_source("def f() -> None:\n    print(" + expression + ")\n"); }
    catch (const taipan::DiagnosticError& error) {
        if (std::string(error.what()).find(message) == std::string::npos) throw std::runtime_error(error.what());
        return;
    }
    throw std::runtime_error("invalid numeric string accepted: " + expression);
}
}
int main() {
    try {
        for (const auto* expression : {
            "int(\"42\")", "int(\" -9_223_372_036_854_775_808 \")", "int(\"ff\", 16)",
            "int(\"0x_ff\", base=0)", "int(\"٠١٢\")", "int(\"１２３\")", "int(\"000_0\", 0)",
            "float(\" +1_2.5e-1 \")", "float(\"١.٥\")", "float(\"-Infinity\")", "float(\"NaN\")",
            "float(\"1e999\")", "float(\"-1e-999\")", "float(\".5\")", "float(\"1.\")"})
            (void)taipan::analyze_source(std::string("def f() -> None:\n    x: auto = ") + expression + "\n    print(x)\n");
        (void)taipan::analyze_source("def parse(value: str, base: u32) -> i64:\n    return int(value, base=base)\n");
        for (const auto* expression : {"int(\"\")", "int(\"1__2\")", "int(\"1_\")", "int(\"+\")", "int(\"0x\",0)",
                "int(\"01\",0)", "int(\"0_1\",0)", "int(\"1.0\")", "int(\"12\\034\")", "int(\"1 2\")",
                "float(\"1__2\")", "float(\".\")", "float(\"1e+\")", "float(\"1_.0\")", "float(\"0x1p2\")",
                "float(\"nan(1)\")", "float(\"1\\0\")", "float(\"1.2.3\")", "float(\"1e1_\")"})
            reject(expression, "invalid numeric string");
        // Huge negative exponents must dominate long significands in static
        // folding just as they do in the runtime parser.
        (void)taipan::analyze_source("def f() -> i64:\n    return int(float(\"1" + std::string(1000001, '0') + "e-2000000\"))\n");
        reject("int(\"9223372036854775808\")", "i64 range");
        reject("int(\"-9223372036854775809\")", "i64 range");
        reject("int(\"1\",1)", "base must");
        reject("int(\"1\",37)", "base must");
        reject("int(1,10)", "requires a str");
        reject("int(\"1\",True)", "base requires an integer");
        reject("float(\"1\",2)", "zero or one");
        reject("i8(int(\"128\"))", "out of range");
        reject("int(float(\"nan\"))", "out of range");
        reject("int(float(\"inf\"))", "out of range");
        std::cout << "numeric string grammar, static diagnostics and type inference passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
