#include "index.hpp"
#include "taipan/syntax/lexer.hpp"

namespace fang {
Json legend() {
    // Ordered like Role. Leave comments, strings and syntax to the TextMate grammar.
    return obj({{"tokenTypes", array({"variable", "parameter", "function", "method", "struct", "property", "enum",
                                      "interface", "type", "decorator", "namespace", "enumMember"})},
                {"tokenModifiers", array({"declaration", "modification", "defaultLibrary"})}});
}

Json semantic_tokens(const Document& doc) {
    auto index = index_document(doc);
    try {
        auto previous = taipan::TokenKind::Eof;
        for (const auto& token : taipan::Lexer(doc.text).lex()) {
            using enum taipan::TokenKind;
            if (token.kind == Identifier) {
                if (previous == At)
                    index[token.span] = {{}, Decorator};
                else if (previous == Import || previous == From)
                    index.try_emplace(token.span, Occurrence{{}, Namespace});
            }
            previous = token.kind;
        }
    } catch (const taipan::DiagnosticError&) {
    }
    Json data = array();
    size_t byte = 0;
    int line = 0, column = 0, last_line = 0, last_column = 0;
    auto advance = [&](size_t end) {
        while (byte < end) {
            unsigned char c = doc.text[byte++];
            if (c == '\n') {
                ++line;
                column = 0;
            } else if (c != '\r' && (c & 0xc0) != 0x80)
                column += c >= 0xf0 ? 2 : 1;
        }
    };
    for (const auto& [span, occ] : index) {
        if (span.start < byte || span.end > doc.text.size()) continue;
        advance(span.start);
        const auto start = column;
        advance(span.end);
        data.add(line - last_line);
        data.add(line == last_line ? start - last_column : start);
        data.add(column - start);
        data.add(static_cast<int>(occ.role));
        data.add(int(occ.declaration) | (occ.write ? 2 : 0) | (occ.builtin ? 4 : 0));
        last_line = line;
        last_column = start;
    }
    return obj({{"data", data}});
}

Json lenses(const Document& doc) {
    Json result = array();
    if (!doc.analysis || doc.recovered) return result;
    for (const auto& [id, symbol] : doc.analysis->semantics.contract_results) {
        const auto& fn = doc.analysis->ast.function(id);
        if (!doc.analysis->sources.primary(fn.span)) continue;
        auto command = obj({{"title", "Verify contract"},
                            {"command", "taipan.verifyContract"},
                            {"arguments", array({doc.uri, fn.name, doc.version})}});
        result.add(obj({{"range", range(doc.text, {fn.span.start, fn.span.start})}, {"command", command}}));
    }
    return result;
}
} // namespace fang
