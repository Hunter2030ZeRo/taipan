#include <clang-c/Index.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdint>
#include <limits>
#ifdef __linux__
#include <link.h>
#endif

namespace {
std::string string(CXString value) {
    const auto* data = clang_getCString(value);
    std::string result = data ? data : "";
    clang_disposeString(value);
    return result;
}
struct Index {
    CXIndex value = clang_createIndex(0, 0);
    ~Index() { clang_disposeIndex(value); }
};
struct Unit {
    CXTranslationUnit value{};
    ~Unit() { if (value) clang_disposeTranslationUnit(value); }
};
struct Parameter { std::string native, type; bool c_string{}; };
struct Function {
    std::string name, native, usr, result, native_result, error;
    std::vector<Parameter> parameters;
};
struct Importer {
    CXTranslationUnit unit;
    bool cpp;
    std::map<std::string, std::string> types;
    std::map<std::string, std::string> identities;
    std::map<std::string, std::map<std::string, Function>> functions;
    std::map<std::string, std::string> constants;
    std::map<std::string, std::string> unsupported;
    std::set<std::string> literal_macros;

    std::string name(CXCursor cursor, const char* separator) {
        auto result = string(clang_getCursorSpelling(cursor));
        for (auto parent = clang_getCursorSemanticParent(cursor); !clang_Cursor_isNull(parent)
             && clang_getCursorKind(parent) != CXCursor_TranslationUnit; parent = clang_getCursorSemanticParent(parent)) {
            const auto kind = clang_getCursorKind(parent);
            if (kind == CXCursor_Namespace) {
                const auto scope = string(clang_getCursorSpelling(parent));
                if (scope.empty()) throw std::runtime_error("anonymous namespaces have no foreign API");
                result = scope + separator + result;
            } else if (kind != CXCursor_LinkageSpec && kind != CXCursor_EnumDecl)
                throw std::runtime_error("member functions and nested class types await explicit C++ adapters");
        }
        return result;
    }
    std::string opaque(CXType type) {
        const auto declaration = clang_getTypeDeclaration(type);
        std::string result;
        if (!clang_Cursor_isNull(declaration)) result = name(declaration, ".");
        if (result.empty()) {
            result = "c_" + string(clang_getTypeSpelling(type));
            for (auto& ch : result) if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') && !(ch >= '0' && ch <= '9') && ch != '_') ch = '_';
        }
        types.emplace(result, "");
        identities[result] = clang_Cursor_isNull(declaration) ? "primitive:" + string(clang_getTypeSpelling(type)) : string(clang_getCursorUSR(declaration));
        return result;
    }
    std::string type(CXType original, bool pointee = false) {
        auto value = clang_getUnqualifiedType(clang_getCanonicalType(original));
        if (clang_getAddressSpace(value)) throw std::runtime_error("non-default address space");
        if (value.kind == CXType_Record && clang_Type_getNumTemplateArguments(value) >= 0)
            throw std::runtime_error("C++ template types require an explicit adapter");
        const auto size = clang_Type_getSizeOf(value);
        switch (value.kind) {
        case CXType_Void: return pointee ? opaque(value) : "None";
        case CXType_Bool: if (size == 1) return "bool"; break;
        case CXType_Char_S: case CXType_SChar: if (size == 1) return "i8"; break;
        case CXType_Char_U: case CXType_UChar: if (size == 1) return "u8"; break;
        case CXType_Short: if (size == 2) return "i16"; break;
        case CXType_UShort: if (size == 2) return "u16"; break;
        case CXType_Int:
        case CXType_Long:
        case CXType_LongLong:
            if (size == 4) return "i32";
            if (size == 8) return "i64";
            break;
        case CXType_UInt:
        case CXType_ULong:
        case CXType_ULongLong:
            if (size == 4) return "u32";
            if (size == 8) return "u64";
            break;
        case CXType_Float: if (size == 4) return "f32"; break;
        case CXType_Double: if (size == 8) return "f64"; break;
        case CXType_Enum: return type(clang_getEnumDeclIntegerType(clang_getTypeDeclaration(value)), pointee);
        case CXType_Pointer: {
            const auto target = clang_getPointeeType(value);
            const auto canonical = clang_getCanonicalType(target);
            if (canonical.kind == CXType_FunctionProto || canonical.kind == CXType_FunctionNoProto)
                throw std::runtime_error("function pointers/callbacks are not implemented");
            if (size != sizeof(void*)) throw std::runtime_error("foreign pointer size differs from host");
            return type(target, true) + "*";
        }
        default: break;
        }
        if (pointee && (value.kind == CXType_Record || value.kind == CXType_Char_S || value.kind == CXType_Char_U
            || value.kind == CXType_SChar || value.kind == CXType_UChar || value.kind == CXType_Short
            || value.kind == CXType_UShort || value.kind == CXType_ULong || value.kind == CXType_ULongLong)) return opaque(value);
        throw std::runtime_error("type is not yet representable in Taipan: " + string(clang_getTypeSpelling(value)));
    }
    void function(CXCursor cursor) {
        Function result;
        result.name = name(cursor, ".");
        if (result.name.empty() || result.name.starts_with('_')) return;
        result.native = name(cursor, "::");
        result.usr = string(clang_getCursorUSR(cursor));
        try {
            if (clang_getCursorAvailability(cursor) == CXAvailability_NotAvailable
                || clang_getCursorAvailability(cursor) == CXAvailability_NotAccessible)
                throw std::runtime_error("declaration is unavailable in this Clang configuration");
            const auto signature = clang_getCursorType(cursor);
            if (clang_isFunctionTypeVariadic(signature)) throw std::runtime_error("variadic functions are not implemented");
            if (signature.kind != CXType_FunctionProto) throw std::runtime_error("a complete function prototype is required");
            if (clang_getFunctionTypeCallingConv(signature) != CXCallingConv_C) throw std::runtime_error("non-C calling convention");
            auto native_result = clang_getCursorResultType(cursor);
            result.result = type(native_result);
            result.native_result = string(clang_getTypeSpelling(clang_getUnqualifiedType(clang_getCanonicalType(native_result))));
            const int count = clang_Cursor_getNumArguments(cursor);
            if (count < 0 || count > 1024) throw std::runtime_error("unsupported parameter count");
            for (int i = 0; i < count; ++i) {
                const auto parameter = clang_getCursorType(clang_Cursor_getArgument(cursor, i));
                const auto canonical = clang_getCanonicalType(parameter);
                const auto target = canonical.kind == CXType_Pointer ? clang_getPointeeType(canonical) : CXType{};
                const bool literal = (target.kind == CXType_Char_S || target.kind == CXType_Char_U) && clang_isConstQualifiedType(target);
                result.parameters.push_back({string(clang_getTypeSpelling(clang_getUnqualifiedType(clang_getCanonicalType(parameter)))), type(parameter), literal});
            }
        } catch (const std::exception& error) { result.error = error.what(); }
        functions[result.name].insert_or_assign(result.usr, std::move(result));
    }
    void constant(CXCursor cursor) {
        const auto key = name(cursor, ".");
        const auto underlying = clang_getCanonicalType(clang_getEnumDeclIntegerType(clang_getCursorSemanticParent(cursor)));
        const bool is_unsigned = underlying.kind == CXType_UChar || underlying.kind == CXType_UShort || underlying.kind == CXType_UInt
            || underlying.kind == CXType_ULong || underlying.kind == CXType_ULongLong;
        constants[key] = is_unsigned ? std::to_string(clang_getEnumConstantDeclUnsignedValue(cursor)) : std::to_string(clang_getEnumConstantDeclValue(cursor));
    }
    void macro(CXCursor cursor) {
        const auto key = string(clang_getCursorSpelling(cursor));
        if (key.empty() || key.starts_with('_')) return;
        unsupported[key] = "only object macros containing an integer literal are imported; use a function adapter";
        if (clang_Cursor_isMacroFunctionLike(cursor)) return;
        CXToken* tokens{};
        unsigned count{};
        clang_tokenize(unit, clang_getCursorExtent(cursor), &tokens, &count);
        std::vector<std::string> text;
        for (unsigned i = 1; i < count; ++i) text.push_back(string(clang_getTokenSpelling(unit, tokens[i])));
        clang_disposeTokens(unit, tokens, count);
        while (text.size() >= 3 && text.front() == "(" && text.back() == ")") {
            text.erase(text.begin()); text.pop_back();
        }
        std::string literal;
        if (text.size() == 1) literal = text.front();
        else if (text.size() == 2 && (text.front() == "-" || text.front() == "+")) literal = text.front() + text.back();
        else return;
        try {
            std::size_t used;
            if (literal.starts_with('-') || literal.starts_with('+')) literal.erase(literal.begin());
            (void)std::stoull(literal, &used, 0);
            for (const auto suffix : literal.substr(used)) if (suffix != 'u' && suffix != 'U' && suffix != 'l' && suffix != 'L') return;
            literal_macros.insert(key);
        } catch (const std::exception&) {}
    }
    void evaluate_macros(CXIndex index, const char* path, const std::vector<const char*>& arguments) {
        if (literal_macros.empty()) return;
        std::ifstream original(path);
        std::string source((std::istreambuf_iterator<char>(original)), {});
        std::map<std::string, std::string> probes;
        for (const auto& key : literal_macros) {
            const auto probe = "__taipan_macro_" + std::to_string(probes.size());
            probes.emplace(probe, key);
            source += "\n#ifdef " + key + "\nstatic const __typeof__(" + key + ") " + probe + " = " + key + ";\n#endif\n";
        }
        CXUnsavedFile input{path, source.data(), static_cast<unsigned long>(source.size())};
        Unit evaluated;
        if (clang_parseTranslationUnit2(index, path, arguments.data(), arguments.size(), &input, 1,
                CXTranslationUnit_SkipFunctionBodies, &evaluated.value) != CXError_Success)
            throw std::runtime_error("cannot evaluate integer macros");
        struct Context { Importer* importer; std::map<std::string, std::string>* probes; } context{this, &probes};
        clang_visitChildren(clang_getTranslationUnitCursor(evaluated.value), [](CXCursor cursor, CXCursor, CXClientData data) {
            auto& context = *static_cast<Context*>(data);
            const auto probe = context.probes->find(string(clang_getCursorSpelling(cursor)));
            if (probe == context.probes->end()) return CXChildVisit_Continue;
            const auto value = clang_Cursor_Evaluate(cursor);
            if (value && clang_EvalResult_getKind(value) == CXEval_Int) {
                context.importer->constants[probe->second] = clang_EvalResult_isUnsignedInt(value)
                    ? std::to_string(clang_EvalResult_getAsUnsigned(value)) : std::to_string(clang_EvalResult_getAsLongLong(value));
                context.importer->unsupported.erase(probe->second);
            }
            if (value) clang_EvalResult_dispose(value);
            return CXChildVisit_Continue;
        }, &context);
    }
    void visit(CXCursor cursor) {
        clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData context) {
            auto& importer = *static_cast<Importer*>(context);
            try {
                const auto kind = clang_getCursorKind(child);
                if (kind == CXCursor_FunctionDecl) importer.function(child);
                else if (kind == CXCursor_MacroDefinition) importer.macro(child);
                else if (kind == CXCursor_EnumConstantDecl) importer.constant(child);
                else if (kind == CXCursor_TypedefDecl || kind == CXCursor_TypeAliasDecl) {
                    const auto key = importer.name(child, ".");
                    if (!key.empty() && !key.starts_with('_')) {
                        try {
                            const auto value = clang_getTypedefDeclUnderlyingType(child);
                            const auto target = importer.type(value, clang_getCanonicalType(value).kind == CXType_Record);
                            if (target != key) importer.types.insert_or_assign(key, target);
                        } catch (const std::exception& error) { importer.unsupported[key] = error.what(); }
                    }
                } else if (kind == CXCursor_VarDecl) {
                    const auto key = importer.name(child, ".");
                    if (!key.empty() && !key.starts_with('_')) importer.unsupported[key] = "external variables and C++ constants require an explicit function adapter";
                }
                if (kind == CXCursor_Namespace || kind == CXCursor_LinkageSpec || kind == CXCursor_EnumDecl) return CXChildVisit_Recurse;
            } catch (const std::exception&) { /* Non-public nested declarations are not import candidates. */ }
            return CXChildVisit_Continue;
        }, this);
    }
};
}

int main(int argc, char** argv) {
    if (argc < 7 || std::string(argv[6]) != "--") {
        std::cerr << "usage: taipan-interop unit bridge manifest symbol-prefix <c|cpp> -- [Clang arguments]\n";
        return 2;
    }
    try {
        const bool cpp = std::string(argv[5]) == "cpp";
        std::vector<const char*> arguments{"-x", cpp ? "c++" : "c", cpp ? "-std=c++20" : "-std=c17"};
        for (int i = 7; i < argc; ++i) arguments.push_back(argv[i]);
        Index index;
        Unit unit;
        if (clang_parseTranslationUnit2(index.value, argv[1], arguments.data(), arguments.size(), nullptr, 0,
                CXTranslationUnit_SkipFunctionBodies | CXTranslationUnit_DetailedPreprocessingRecord, &unit.value) != CXError_Success)
            throw std::runtime_error("Clang could not parse the header translation unit");
        bool errors = false;
        for (unsigned i = 0; i < clang_getNumDiagnostics(unit.value); ++i) {
            auto diagnostic = clang_getDiagnostic(unit.value, i);
            if (clang_getDiagnosticSeverity(diagnostic) >= CXDiagnostic_Error) {
                errors = true;
                std::cerr << string(clang_formatDiagnostic(diagnostic, clang_defaultDiagnosticDisplayOptions())) << '\n';
            }
            clang_disposeDiagnostic(diagnostic);
        }
        if (errors) throw std::runtime_error("header contains Clang errors");
        Importer importer{unit.value, cpp, {}, {}, {}, {}, {}, {}};
        importer.visit(clang_getTranslationUnitCursor(unit.value));
        importer.evaluate_macros(index.value, argv[1], arguments);
        std::ofstream manifest(argv[3]);
        std::ofstream bridge(argv[2]);
        std::ifstream input(argv[1]);
        bridge << input.rdbuf();
        bridge << "\n#include <string.h>\n#include <stdio.h>\n#include <stdlib.h>\n";
        manifest << "TAIPAN-IMPORT 2\n";
        std::set<std::string> files;
        clang_getInclusions(unit.value, [](CXFile file, CXSourceLocation*, unsigned, CXClientData context) {
            const auto path = std::filesystem::weakly_canonical(string(clang_getFileName(file)));
            if (path.is_absolute()) static_cast<std::set<std::string>*>(context)->insert(path.string());
        }, &files);
        files.erase(std::filesystem::weakly_canonical(argv[1]).string());
#ifdef __linux__
        dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* context) {
            const std::filesystem::path path(info->dlpi_name);
            if (path.is_absolute()) static_cast<std::set<std::string>*>(context)->insert(std::filesystem::canonical(path).string());
            return 0;
        }, &files);
#endif
        for (const auto& [name, target] : importer.types) manifest << "type " << std::quoted(name) << ' ' << std::quoted(target) << ' ' << std::quoted(importer.identities[name]) << '\n';
        for (const auto& [name, value] : importer.constants) manifest << "constant " << std::quoted(name) << ' ' << std::quoted(value) << '\n';
        for (const auto& [name, reason] : importer.unsupported)
            if (!importer.functions.contains(name)) manifest << "unsupported " << std::quoted(name) << ' ' << std::quoted(reason) << '\n';
        unsigned number = 0;
        for (const auto& [name, overloads] : importer.functions) {
            const auto& function = overloads.begin()->second;
            const auto error = overloads.size() > 1 ? std::string("overload selection is not implemented; provide an explicit non-overloaded adapter") : function.error;
            if (!error.empty()) {
                manifest << "unsupported " << std::quoted(name) << ' ' << std::quoted(error) << '\n';
                continue;
            }
            const auto symbol = std::string(argv[4]) + std::to_string(number++);
            manifest << "function " << std::quoted(name) << ' ' << std::quoted(symbol) << ' ' << std::quoted(function.result) << ' ' << function.parameters.size();
            for (const auto& parameter : function.parameters) manifest << ' ' << std::quoted(parameter.type) << ' ' << parameter.c_string;
            manifest << '\n';
            if (cpp) bridge << "extern \"C\" ";
            bridge << "void " << symbol << "(void* out, void** args)" << (cpp ? " noexcept" : "") << " {\n";
            if (cpp) bridge << "try {\n";
            for (std::size_t i = 0; i < function.parameters.size(); ++i) {
                const auto& parameter = function.parameters[i];
                bridge << parameter.native << " a" << i << "; memcpy(&a" << i << ", args[" << i << "], sizeof(a" << i << "));\n";
            }
            if (function.result != "None") bridge << function.native_result << " result = ";
            bridge << function.native << '(';
            for (std::size_t i = 0; i < function.parameters.size(); ++i) { if (i) bridge << ','; bridge << 'a' << i; }
            bridge << ");\n";
            if (function.result == "bool") bridge << "unsigned char normalized = result ? 1 : 0; memcpy(out, &normalized, 1);\n";
            else if (function.result != "None") bridge << "memcpy(out, &result, sizeof(result));\n";
            if (cpp) bridge << "} catch (...) { fputs(\"Taipan FFI: C++ exception crossed a foreign call\\n\", stderr); abort(); }\n";
            bridge << "}\n";
        }
        bridge.close();
        // The generated bridge itself includes support headers. Track those too.
        Unit bridge_unit;
        if (clang_parseTranslationUnit2(index.value, argv[2], arguments.data(), arguments.size(), nullptr, 0,
                CXTranslationUnit_SkipFunctionBodies, &bridge_unit.value) != CXError_Success)
            throw std::runtime_error("cannot discover bridge dependencies");
        clang_getInclusions(bridge_unit.value, [](CXFile file, CXSourceLocation*, unsigned, CXClientData context) {
            const auto path = std::filesystem::weakly_canonical(string(clang_getFileName(file)));
            if (path.is_absolute()) static_cast<std::set<std::string>*>(context)->insert(path.string());
        }, &files);
        files.erase(std::filesystem::weakly_canonical(argv[2]).string());
        for (const auto& file : files) manifest << "file " << std::quoted(file) << '\n';
        manifest << "end\n";
        manifest.close();
        if (!bridge || !manifest) throw std::runtime_error("cannot write foreign bridge or manifest");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "taipan-interop: " << error.what() << '\n';
        return 1;
    }
}
