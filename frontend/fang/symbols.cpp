#include "index.hpp"
#include "taipan/syntax/lexer.hpp"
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

    Target target(const Symbol& symbol) const {
        auto* f = file(symbol.definition);
        if (!f || symbol.name.empty()) return {};
        return {f->path, {symbol.definition.start - f->base, symbol.definition.end - f->base}};
    }

    bool source_protocol(const AstProto& proto) const {
        // Embedded prelude spans refer to a different source. An imported
        // protocol can have a module prefix and a concrete type suffix.
        auto base = proto.name.substr(0, proto.name.find('['));
        return declaration(proto.span, "proto", 8).name == base.substr(base.rfind('.') + 1);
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
            while (at != std::string::npos && at + f->base < span.end &&
                   word(f->text, at) != Span{at, at + name.size()})
                at = f->text.find(name, at + 1);
            if (at == std::string::npos || at + f->base + name.size() > span.end) return;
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
                for (const auto& p : arm.bindings) {
                    auto span = p.span;
                    if (p.field) {
                        if (auto* f = file(span)) {
                            auto start = f->text.find('(', span.start - f->base);
                            if (start != std::string::npos && start + f->base < span.end)
                                span.start = start + f->base + 1;
                        }
                    }
                    bind(p.variable, p.name, span);
                }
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

void MethodLinks::collect(const Document& doc, const std::string& spelling, const std::string& replacement) {
    Lookup lookup{*doc.analysis};
    const auto& model = lookup.model;
    const auto& ast = lookup.ast;
    auto method = [&](Span span) { return lookup.target(lookup.declaration(span, "def", 2)); };
    auto link = [&](const AstProto& proto, const Target& implementation) {
        for (const auto& requirement : proto.requirements) {
            if (requirement.name != spelling) continue;
            if (!lookup.source_protocol(proto)) {
                fixed.insert(implementation);
                continue;
            }
            const auto declaration = method(requirement.span);
            edges[declaration].insert(implementation);
            edges[implementation].insert(declaration);
        }
    };

    // Only the frontend's checked conformance connects concrete declarations.
    std::map<TypeId, const StructInfo*> structures;
    for (const auto& s : model.structures)
        structures[s.type] = &s;
    for (const auto& conformance : model.conformances) {
        const auto& methods = structures.at(conformance.type)->methods;
        const auto it = methods.find(spelling);
        if (it == methods.end()) continue;
        const auto& proto = model.protocols.at(conformance.proto.value);
        link(ast.protocol(proto.id), method(ast.function(it->second).span));
    }

    // Uninstantiated generic structures have no concrete type yet. Their
    // module-resolved @follows arguments still identify the source protocol.
    const auto& original = ast.generic_source() ? *ast.generic_source() : ast;
    for (const auto& s : original.structures()) {
        if (s.generics.empty()) continue;
        for (auto id : s.methods) {
            const auto& fn = original.function(id);
            if (fn.name != spelling) continue;
            const auto implementation = method(fn.span);
            for (auto other : s.methods)
                if (id != other && original.function(other).name == replacement) fixed.insert(implementation);
            for (const auto& field : s.fields)
                if (field.name == replacement) fixed.insert(implementation);
            for (const auto& attr : s.attributes) {
                if (attr.name != "follows") continue;
                for (auto arg : attr.arguments) {
                    if (auto* apply = std::get_if<AstTypeApplyExpr>(&original.expr(arg).kind)) arg = apply->object;
                    auto* name = std::get_if<AstNameExpr>(&original.expr(arg).kind);
                    if (!name) continue;
                    for (const auto& proto : original.protocols())
                        if (proto.name == name->name) link(proto, implementation);
                }
            }
        }
    }
    if (replacement.empty() || replacement == spelling) return;
    for (const auto& proto : original.protocols()) {
        if (proto.generics.empty() || !lookup.source_protocol(proto)) continue;
        if (std::ranges::none_of(proto.requirements, [&](const auto& fn) { return fn.name == replacement; }))
            continue;
        for (const auto& fn : proto.requirements)
            if (fn.name == spelling) fixed.insert(method(fn.span));
    }
}

Index index_document(const Document& doc) {
    Index index;
    if (!doc.analysis) return index;
    Lookup lookup{*doc.analysis};
    lookup.bindings();
    const auto& model = lookup.model;
    const auto& ast = lookup.ast;
    const auto& text = doc.text;
    const auto& path = lookup.sources.files.front().path;
    std::map<size_t, Token> tokens;
    try {
        for (const auto& t : Lexer(text).lex())
            if (t.kind != TokenKind::Indent && t.kind != TokenKind::Dedent)
                tokens.insert_or_assign(t.span.start, t);
    } catch (const DiagnosticError&) {
        return {};
    }

    // Only real identifier tokens can become edits. Desugaring creates
    // synthetic symbols, and some expressions cover a whole qualified path.
    auto put = [&](Span span, Occurrence occ) {
        auto it = tokens.find(span.start);
        if (it == tokens.end() || it->second.kind != TokenKind::Identifier || it->second.span != span) return;
        if (occ.target.name.end && occ.target.path == path && span == occ.target.name) occ.declaration = true;
        if (!occ.target.name.end && index.contains(span)) return;
        index[span] = std::move(occ);
    };
    auto occurrence = [&](const Symbol& symbol, Role role) -> Occurrence { return {lookup.target(symbol), role}; };
    auto use = [&](Span span, Occurrence occ) {
        if (span.end > text.size() || span.end == 0 || !occ.target.name.end) return;
        // A specialised callee can cover the full f[T] spelling.
        if (text[span.end - 1] == ']') {
            auto it = tokens.lower_bound(span.end);
            int depth = 0;
            while (it != tokens.begin()) {
                const auto& t = (--it)->second;
                if (t.span.start < span.start) return;
                if (t.kind == TokenKind::RBracket) ++depth;
                if (t.kind == TokenKind::LBracket && !--depth) {
                    if (it == tokens.begin()) return;
                    span.end = std::prev(it)->second.span.end;
                    break;
                }
            }
        }
        auto name = word(text, span.end);
        if (name.end != span.end || name.start < span.start) return;
        put(name, occ);
    };
    std::map<SymbolId, Occurrence> locals;
    std::set<SymbolId> parameters;
    for (const auto& f : model.functions)
        for (const auto& p : f.parameters)
            parameters.insert(p.symbol);
    for (const auto& [id, local] : lookup.locals) {
        auto occ = occurrence(local, parameters.contains(id) ? Parameter : Variable);
        locals[id] = occ;
        if (occ.target.path == path) put(occ.target.name, occ);
    }
    std::map<std::string, Occurrence> nominal;
    std::map<std::pair<std::string, std::string>, Occurrence> exports;
    auto declare = [&](const Symbol& sym, Role role, bool exported) {
        auto occ = occurrence(sym, role);
        if (occ.target.name.end) {
            if (occ.target.path == path) put(occ.target.name, occ);
            if (exported) exports[{occ.target.path, sym.name}] = occ;
        }
        return occ;
    };
    for (const auto& f : model.functions) {
        const auto& fn = ast.function(f.id);
        declare(lookup.function(f.id), fn.owner ? Method : Function, !fn.owner);
    }
    auto field = [&](const auto& f) { return Symbol{f.name, {}, {f.span.start, f.span.start + f.name.size()}, 5}; };
    for (const auto& s : ast.structures()) {
        nominal[s.name] = declare(lookup.declaration(s.span, "struct", 22), Structure, true);
        for (const auto& f : s.fields)
            declare(field(f), Field, false);
    }
    for (const auto& e : ast.enums()) {
        nominal[e.name] = declare(lookup.declaration(e.span, "enum", 13), Enum, true);
        for (const auto& v : e.variants)
            declare(field(v), EnumMember, false);
    }
    for (const auto& p : ast.protocols())
        if (lookup.source_protocol(p))
            nominal[p.name] = declare(lookup.declaration(p.span, "proto", 8), Interface, true);

    // Use the pre-specialisation tree for annotations. A T in the source
    // must not become a reference to whatever type was instantiated last.
    const auto& original = ast.generic_source() ? *ast.generic_source() : ast;
    for (const auto& fn : original.functions())
        if (!fn.generics.empty())
            declare(lookup.declaration(fn.span, "def", 3), fn.owner ? Method : Function, !fn.owner);
    for (const auto& s : original.structures())
        if (!s.generics.empty())
            nominal[s.name] = declare(lookup.declaration(s.span, "struct", 22), Structure, true);
    for (const auto& e : original.enums())
        if (!e.generics.empty()) nominal[e.name] = declare(lookup.declaration(e.span, "enum", 13), Enum, true);
    for (const auto& p : original.protocols())
        if (!p.generics.empty() && lookup.source_protocol(p))
            nominal[p.name] = declare(lookup.declaration(p.span, "proto", 8), Interface, true);

    std::map<std::string, Target> aliases;
    std::map<std::string, Occurrence> namespaces;
    for (const auto& imp : ast.module_imports) {
        if (!lookup.sources.primary(imp.span) || !doc.imports.contains(imp.module)) continue;
        if (!imp.alias.empty()) {
            for (auto it = tokens.lower_bound(imp.span.start); it != tokens.end() && it->first < imp.span.end;
                 ++it) {
                if (it->second.text != imp.alias || it == tokens.begin() ||
                    std::prev(it)->second.kind != TokenKind::As)
                    continue;
                Occurrence ns{{path, it->second.span}, Namespace};
                namespaces[imp.alias] = ns;
                put(it->second.span, ns);
                break;
            }
        }
        for (const auto& n : imp.names) {
            auto it = exports.find({doc.imports.at(imp.module), n.name});
            if (it == exports.end()) continue;
            put({n.span.start, n.span.start + n.name.size()}, it->second);
            if (n.span.end > n.span.start + n.name.size()) {
                auto alias = it->second;
                alias.alias = true;
                aliases[n.alias] = alias.target;
                put({n.span.end - n.alias.size(), n.span.end}, alias);
            }
        }
    }

    auto type_use = [&](auto&& self, const AstNamedType& t) -> void {
        if (!lookup.sources.primary(t.span)) return;
        // The span can also include generic arguments or pointer suffixes.
        auto it = tokens.find(t.span.start);
        while (it != tokens.end() && it->second.span.end <= t.span.end) {
            const auto& tok = it->second;
            if (tok.kind == TokenKind::Identifier && std::next(it) != tokens.end() &&
                std::next(it)->second.kind == TokenKind::Dot)
                put(tok.span, {{}, Namespace});
            else if (tok.kind == TokenKind::Identifier) {
                if (nominal.contains(t.name))
                    put(tok.span, nominal.at(t.name));
                else if (!index.contains(tok.span))
                    put(tok.span, {{}, TypeName, false, false, true});
            }
            if (++it == tokens.end() || it->second.kind != TokenKind::Dot) break;
            ++it;
        }
        for (const auto& arg : t.arguments)
            self(self, arg);
    };
    auto bounds = [&](const auto& decl) {
        for (const auto& p : decl.generics)
            if (p.bound) type_use(type_use, *p.bound);
    };
    auto signature = [&](const AstFunction& fn) {
        bounds(fn);
        for (const auto& p : fn.parameters)
            if (p.name != "self") type_use(type_use, p.type);
        type_use(type_use, fn.return_type);
    };
    for (const auto& fn : original.functions())
        signature(fn);
    for (const auto& p : original.protocols()) {
        if (!lookup.source_protocol(p)) continue;
        bounds(p);
        for (const auto& fn : p.requirements) {
            declare(lookup.declaration(fn.span, "def", 2), Method, false);
            signature(fn);
        }
    }
    for (const auto& s : original.structures()) {
        bounds(s);
        if (!s.generics.empty())
            for (auto id : s.methods)
                declare(lookup.declaration(original.function(id).span, "def", 2), Method, false);
        for (const auto& f : s.fields)
            type_use(type_use, f.type);
        for (const auto& attr : s.attributes) {
            if (attr.name != "follows" && attr.name != "resource") continue;
            for (auto id : attr.arguments) {
                const auto& expr = original.expr(id);
                if (!lookup.sources.primary(expr.span)) continue;
                auto* applied = std::get_if<AstTypeApplyExpr>(&expr.kind);
                const auto& base = applied ? original.expr(applied->object) : expr;
                auto* name = std::get_if<AstNameExpr>(&base.kind);
                if (!name) continue;
                if (attr.name == "follows" && nominal.contains(name->name)) use(base.span, nominal.at(name->name));
                if (attr.name == "resource") {
                    for (const auto& f : model.functions)
                        if (ast.function(f.id).name == name->name)
                            use(base.span, occurrence(lookup.function(f.id), Function));
                }
            }
        }
    }
    for (const auto& e : original.enums()) {
        bounds(e);
        for (const auto& v : e.variants)
            for (const auto& f : v.fields)
                type_use(type_use, f.type);
    }
    for (const auto& stmt : original.statements())
        if (auto* v = std::get_if<AstVariableStmt>(&stmt.kind)) type_use(type_use, v->type);
    for (const auto& e : original.expressions())
        if (auto* apply = std::get_if<AstTypeApplyExpr>(&e.kind))
            for (const auto& t : apply->arguments)
                type_use(type_use, t);

    // Constructors and match arms share the enum's semantic variant tag.
    auto variant = [&](TypeId type, uint32_t tag, Span span) {
        if (!lookup.sources.primary(span) || span.end > text.size()) return;
        for (const auto& info : model.enums) {
            if (info.type != type || info.standard_result) continue;
            const auto& e = ast.enums().at(info.id.value);
            const auto& v = e.variants.at(tag);
            for (auto it = tokens.lower_bound(span.start); it != tokens.end() && it->second.span.end <= span.end;
                 ++it) {
                if (it->second.kind == TokenKind::LParen) break;
                if (it->second.kind != TokenKind::Identifier || it->second.text != v.name || it == tokens.begin())
                    continue;
                auto dot = std::prev(it);
                if (dot->second.kind != TokenKind::Dot || dot == tokens.begin()) continue;
                use({span.start, dot->second.span.start}, nominal.at(e.name));
                put(it->second.span, occurrence(field(v), EnumMember));
                return;
            }
        }
    };
    for (const auto& [id, ctor] : model.enum_constructors)
        variant(ctor.type, ctor.variant, ast.expr(id).span);
    for (const auto& [id, arms] : model.matches) {
        const auto& match = std::get<AstMatchStmt>(ast.stmt(id).kind);
        for (size_t i = 0; i < arms.size(); ++i) {
            const auto& pattern = match.arms.at(i).pattern;
            if (pattern.kind == AstPattern::Kind::Variant && arms[i].tag)
                variant(model.expressions.at(match.value).type, *arms[i].tag, pattern.span);
        }
    }

    for (const auto& [id, info] : model.expressions) {
        const auto& e = ast.expr(id);
        if (!lookup.sources.primary(e.span) || e.span.end > text.size()) continue;
        if (info.symbol && locals.contains(*info.symbol))
            use(e.span, locals.at(*info.symbol));
        else if (info.function) {
            auto sym = lookup.function(*info.function);
            use(e.span, occurrence(sym, sym.kind == 2 ? Method : Function));
        } else if (info.constructor) {
            const auto& s = ast.structure(*info.constructor);
            use(e.span, nominal.at(s.name));
        } else if (info.builtin &&
                   (std::holds_alternative<AstNameExpr>(e.kind) || std::holds_alternative<AstMemberExpr>(e.kind))) {
            put(word(text, e.span.end), {{}, info.receiver_call ? Method : Function, false, false, true});
        } else if (auto* m = std::get_if<AstMemberExpr>(&e.kind); m && info.field) {
            auto object = model.expressions.find(m->object);
            for (const auto& s : model.structures) {
                if (object != model.expressions.end() && s.type == object->second.type &&
                    *info.field < s.fields.size())
                    use(e.span, occurrence(field(s.fields[*info.field]), Field));
            }
        }
    }
    // A generic body can be instantiated with different receivers in different
    // analysis roots. Its source call always belongs to the original bound.
    for (const auto& [member, declaration] : model.generic_method_uses)
        if (lookup.sources.primary(member))
            use(member, occurrence(lookup.declaration(declaration, "def", 2), Method));

    for (const auto& [id, info] : model.assignments) {
        const auto span = ast.stmt(id).span;
        if (!lookup.sources.primary(span) || !locals.contains(info.symbol)) continue;
        auto occ = locals.at(info.symbol);
        occ.write = true;
        put(word(text, span.start), occ);
    }
    for (const auto& [id, info] : model.field_assignments) {
        const auto& stmt = std::get<AstFieldAssignStmt>(ast.stmt(id).kind);
        auto span = ast.expr(stmt.target).span;
        if (span.end <= text.size()) {
            if (auto it = index.find(word(text, span.end)); it != index.end()) it->second.write = true;
        }
    }
    // Named constructor labels belong to the field, not to a local with the same spelling.
    for (const auto& [id, ctor] : model.constructors) {
        const auto& e = ast.expr(id);
        auto* call = std::get_if<AstCallExpr>(&e.kind);
        if (!call || !lookup.sources.primary(e.span)) continue;
        const auto& s = ast.structure(ctor.structure);
        for (size_t i = 0; i < call->argument_names.size(); ++i) {
            if (call->argument_names[i].empty() || i >= ctor.fields.size()) continue;
            auto it = tokens.lower_bound(ast.expr(call->arguments.at(i)).span.start);
            if (it == tokens.begin() || (--it)->second.kind != TokenKind::Equal || it == tokens.begin()) continue;
            const auto& label = (--it)->second;
            if (label.text == call->argument_names[i])
                put(label.span, occurrence(field(s.fields.at(ctor.fields[i])), Field));
        }
    }
    // The module resolver collapses a qualified call to one name. Recover an
    // explicit namespace alias only on the left of a resolved module access.
    for (auto it = tokens.begin(); it != tokens.end(); ++it) {
        const auto& t = it->second;
        if (!namespaces.contains(t.text) || (it != tokens.begin() && std::prev(it)->second.kind == TokenKind::Dot))
            continue;
        auto dot = std::next(it);
        if (dot == tokens.end() || dot->second.kind != TokenKind::Dot || ++dot == tokens.end()) continue;
        auto member = index.find(dot->second.span);
        if (member != index.end() && !member->second.target.path.empty() && member->second.target.path != path)
            put(t.span, namespaces.at(t.text));
    }
    for (auto& [span, occ] : index) {
        auto spelling = text.substr(span.start, span.end - span.start);
        if (auto found = aliases.find(spelling); found != aliases.end() && found->second == occ.target &&
                                                 (span.start == 0 || text[span.start - 1] != '.'))
            occ.alias = true;
    }
    return index;
}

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
