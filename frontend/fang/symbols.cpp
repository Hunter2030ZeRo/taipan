#include "document.hpp"
#include "taipan/tools.hpp"
#include <algorithm>
#include <cctype>

namespace fang {
namespace {
using namespace taipan;

bool identifier(unsigned char c) {
    return std::isalnum(c) || c == '_' || c >= 128;
}
Span word(std::string_view source, size_t pos) {
    Span span{pos, pos};
    while (span.start && identifier(source[span.start - 1]))
        --span.start;
    while (span.end < source.size() && identifier(source[span.end]))
        ++span.end;
    return span;
}

struct Symbol {
    std::string name, detail;
    Span definition;
    int kind;
    std::optional<TypeId> type{};
};

struct Lookup {
    const FrontendResult& front;
    const Ast& ast = front.ast;
    const SemanticModel& model = front.semantics;
    const SourceMap& sources = front.sources;
    std::map<SymbolId, Symbol> locals{};

    std::string type(TypeId id) const { return std::string(model.types.name(id)); }

    const SourceFile* file(Span span) const {
        for (const auto& f : sources.files)
            if (span.start >= f.base && span.start < f.base + f.text.size()) return &f;
        return nullptr;
    }

    // Imported names can be mangled in the semantic model. Use the spelling
    // at the declaration, retaining the global span for cross-file navigation.
    Symbol declaration(Span span, std::string keyword, int kind) const {
        auto* f = file(span);
        if (!f) return {};
        const auto& text = f->text;
        auto start = span.start - f->base;
        if (text.compare(start, keyword.size(), keyword) != 0) return {};
        start = text.find_first_not_of(" \t", start + keyword.size());
        if (start == std::string::npos) return {};
        auto at = word(text, start);
        auto name = text.substr(start, at.end - start);
        return {name, keyword + " " + name, {start + f->base, at.end + f->base}, kind};
    }

    Symbol function(AstFunctionId id) const {
        const auto& fn = ast.function(id);
        const auto& info = model.functions.at(id.value);
        auto symbol = declaration(fn.span, "def", fn.owner ? 2 : 3);
        if (symbol.name.empty()) return {};
        symbol.detail += "(";
        for (size_t i = 0; i < info.parameters.size(); ++i) {
            if (i) symbol.detail += ", ";
            symbol.detail += fn.parameters.at(i).name + ": " + type(info.parameters[i].type);
        }
        symbol.detail += ") -> " + type(info.return_type);
        return symbol;
    }

    void bindings() {
        auto bind = [&](const auto& info, const std::string& name, Span span) {
            auto* f = file(span);
            if (!f || name.empty()) return;
            auto at = f->text.find(name, span.start - f->base);
            if (at == std::string::npos || at + f->base >= span.end) return;
            at += f->base;
            locals.emplace(info.symbol,
                           Symbol{name, name + ": " + type(info.type), {at, at + name.size()}, 6, info.type});
        };
        for (const auto& fn : model.functions) {
            const auto& params = ast.function(fn.id).parameters;
            for (size_t i = 0; i < params.size(); ++i)
                bind(fn.parameters.at(i), params[i].name, params[i].span);
        }
        for (const auto& [id, info] : model.variables) {
            const auto& stmt = ast.stmt(id);
            if (auto* var = std::get_if<AstVariableStmt>(&stmt.kind)) bind(info, var->name, stmt.span);
            if (auto* loop = std::get_if<AstForStmt>(&stmt.kind))
                bind(info, loop->name, {stmt.span.start + 3, stmt.span.end});
            if (auto* guard = std::get_if<AstWithStmt>(&stmt.kind))
                bind(info, guard->name, {ast.expr(guard->context).span.end, stmt.span.end});
        }
        for (const auto& [id, arms] : model.matches)
            for (const auto& arm : arms)
                for (const auto& p : arm.bindings)
                    bind(p.variable, p.name, p.span);
    }

    std::optional<Symbol> resolve(Span at) const {
        for (const auto& [id, local] : locals)
            if (local.definition == at) return local;
        for (const auto& [id, info] : model.assignments)
            if (ast.stmt(id).span.start == at.start && locals.contains(info.symbol)) return locals.at(info.symbol);
        for (const auto& [id, info] : model.expressions) {
            const auto& e = ast.expr(id);
            if (e.span.end != at.end || e.span.start > at.start) continue;
            if (info.symbol && locals.contains(*info.symbol)) return locals.at(*info.symbol);
            if (info.function) return function(*info.function);
            if (info.constructor) return declaration(ast.structure(*info.constructor).span, "struct", 22);
            if (auto* m = std::get_if<AstMemberExpr>(&e.kind); m && info.field) {
                auto object = model.expressions.find(m->object);
                for (const auto& s : model.structures)
                    if (object != model.expressions.end() && s.type == object->second.type) {
                        const auto& field = s.fields.at(*info.field);
                        return Symbol{field.name,
                                      field.name + ": " + type(field.type),
                                      {field.span.start, field.span.start + field.name.size()},
                                      5};
                    }
            }
            if (info.builtin) return Symbol{"", type(info.type), {}, 3};
        }
        for (const auto& fn : model.functions)
            if (auto sym = function(fn.id); sym.definition == at) return sym;
        for (const auto& s : ast.structures())
            if (auto sym = declaration(s.span, "struct", 22); sym.definition == at) return sym;
        return {};
    }

    void complete(const std::string& text, Span at, std::map<std::string, Symbol>& result) const {
        auto add = [&](Symbol s) {
            if (!s.name.empty() && sources.primary(s.definition)) result.insert_or_assign(s.name, s);
        };
        bool member = at.start && text[at.start - 1] == '.';
        std::string receiver;
        if (member) {
            auto prev = word(text, at.start - 1);
            receiver = text.substr(prev.start, prev.end - prev.start);
        }
        Span scope{};
        for (const auto& fn : model.functions) {
            const auto& f = ast.function(fn.id);
            if (!f.owner && !member) add(function(fn.id));
            if (f.span.start <= at.start && at.start <= f.span.end) scope = f.span;
        }
        if (!member) {
            for (const auto& s : ast.structures())
                add(declaration(s.span, "struct", 22));
            for (const auto& e : ast.enums())
                add(declaration(e.span, "enum", 13));
        }
        for (const auto& [id, local] : locals) {
            if (local.definition.start < scope.start || local.definition.end > at.start ||
                local.definition.end > scope.end)
                continue;
            if (!member)
                add(local);
            else if (local.name == receiver) {
                for (const auto& s : model.structures)
                    if (s.type == local.type) {
                        for (const auto& f : s.fields)
                            result[f.name] = {f.name, f.name + ": " + type(f.type), f.span, 5};
                        for (const auto& [name, fn] : s.methods)
                            result[name] = function(fn);
                    }
            }
        }
    }
};
} // namespace

Json Document::query(const std::string& method, const Json& params) const {
    if (method == "textDocument/formatting") {
        try {
            auto formatted = taipan::format_source(text);
            if (formatted == text) return array();
            return array({obj({{"range", range(text, {0, text.size()})}, {"newText", formatted}})});
        } catch (const taipan::DiagnosticError&) {
            return array();
        }
    }
    auto at = word(text, offset(text, params["position"]));
    std::optional<Lookup> lookup;
    if (analysis) {
        lookup.emplace(*analysis);
        lookup->bindings();
    }
    if (method == "textDocument/completion") {
        std::map<std::string, Symbol> items;
        if (!at.start || text[at.start - 1] != '.') {
            for (auto name : {"def",   "return",   "if",     "elif",     "else",  "for",    "in",       "while",
                              "break", "continue", "struct", "proto",    "enum",  "match",  "case",     "import",
                              "from",  "with",     "unsafe", "comptime", "auto",  "True",   "False",    "None",
                              "and",   "or",       "not",    "i8",       "i16",   "i32",    "i64",      "u8",
                              "u16",   "u32",      "u64",    "isize",    "usize", "f32",    "f64",      "bool",
                              "char",  "str",      "Vec",    "Array",    "Slice", "Buffer", "Optional", "Result"})
                items[name] = {name, "Taipan", {}, 14};
            for (auto name : {"print", "len", "range", "assert", "abs", "min", "max", "sum"})
                items[name] = {name, "builtin", {}, 3};
        }
        if (lookup) lookup->complete(text, at, items);
        Json list = array();
        for (const auto& [name, sym] : items)
            list.add(obj({{"label", name}, {"kind", sym.kind}, {"detail", sym.detail}}));
        return list;
    }
    if (!lookup || at.start == at.end) return Json();
    auto sym = lookup->resolve(at);
    if (!sym || sym->detail.empty()) return Json();
    if (method == "textDocument/hover") {
        auto content = obj({{"language", "taipan"}, {"value", sym->detail}});
        return obj({{"contents", content}, {"range", range(text, at)}});
    }
    auto* f = lookup->file(sym->definition);
    if (!f || !sym->definition.end) return Json();
    auto target = f->base == 0 ? uri : file_uri(f->path);
    return obj({{"uri", target},
                {"range", range(f->text, {sym->definition.start - f->base, sym->definition.end - f->base})}});
}
} // namespace fang
