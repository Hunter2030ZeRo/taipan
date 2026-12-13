#include "taipan/syntax/lexer.hpp"

#include <cctype>
#include <string>
#include "taipan/support/diagnostic.hpp"

namespace taipan {

LexedSource Lexer::lex_with_trivia() const {
    LexedSource result{lex(), {}};
    auto gap = [&](std::size_t begin, std::size_t end) {
        while (begin < end) {
            const auto start = begin;
            const bool comment = source_[begin] == '#';
            if (comment) {
                while (begin < end && source_[begin] != '\r' && source_[begin] != '\n') ++begin;
            } else {
                while (begin < end && source_[begin] != '#') ++begin;
            }
            result.trivia.push_back({comment ? TriviaKind::Comment : TriviaKind::Whitespace, {start, begin}});
        }
    };
    std::size_t end = 0;
    for (const auto& token : result.tokens) {
        if (token.kind == TokenKind::Indent || token.kind == TokenKind::Dedent || token.kind == TokenKind::Eof) continue;
        gap(end, token.span.start);
        end = token.span.end;
    }
    gap(end, source_.size());
    return result;
}

std::vector<Token> Lexer::lex() const {
    std::vector<Token> tokens;
    std::vector<std::size_t> indentation{0};
    std::vector<std::pair<TokenKind, Span>> delimiters;
    auto emit = [&](TokenKind kind, std::size_t start, std::size_t end) {
        tokens.push_back({kind, std::string(source_.substr(start, end - start)), {start, end}});
    };
    std::size_t offset = 0;
    while (offset < source_.size()) {
        const auto start = offset;
        std::size_t width = 0;
        while (offset < source_.size() &&
               (source_[offset] == ' ' || source_[offset] == '\t')) {
            width = source_[offset] == '\t' ? (width / 8 + 1) * 8 : width + 1;
            ++offset;
        }
        if (offset == source_.size()) break;
        if (source_[offset] == '#' || source_[offset] == '\n' || source_[offset] == '\r') {
            while (offset < source_.size() && source_[offset] != '\n') ++offset;
            if (offset < source_.size()) ++offset;
            continue;
        }
        if (!delimiters.empty()) {
            // Physical continuation lines do not create indentation tokens.
        } else if (width > indentation.back()) {
            indentation.push_back(width);
            emit(TokenKind::Indent, start, offset);
        } else {
            while (width < indentation.back()) {
                indentation.pop_back();
                emit(TokenKind::Dedent, offset, offset);
            }
            if (width != indentation.back()) {
                throw DiagnosticError(DiagnosticKind::Lex, "inconsistent indentation", {start, offset});
            }
        }
        while (offset < source_.size() && source_[offset] != '\n' && source_[offset] != '\r') {
            const auto begin = offset;
            const auto c = static_cast<unsigned char>(source_[offset]);
            if (c == ' ' || c == '\t') { ++offset; continue; }
            if (c == '#') {
                while (offset < source_.size() && source_[offset] != '\n' && source_[offset] != '\r') ++offset;
                break;
            }
            if (std::isalpha(c) || c == '_') {
                ++offset;
                while (offset < source_.size() &&
                    (std::isalnum(static_cast<unsigned char>(source_[offset])) || source_[offset] == '_')) ++offset;
                const auto word = source_.substr(begin, offset - begin);
                auto kind = TokenKind::Identifier;
                if (word == "def") kind = TokenKind::Def;
                else if (word == "lambda") kind = TokenKind::Lambda;
                else if (word == "try") kind = TokenKind::Try;
                else if (word == "struct") kind = TokenKind::Struct;
                else if (word == "proto") kind = TokenKind::Proto;
                else if (word == "enum") kind = TokenKind::Enum;
                else if (word == "match") kind = TokenKind::Match;
                else if (word == "case") kind = TokenKind::Case;
                else if (word == "None") kind = TokenKind::None;
                else if (word == "is") kind = TokenKind::Is;
                else if (word == "return") kind = TokenKind::Return;
                else if (word == "if") kind = TokenKind::If;
                else if (word == "elif") kind = TokenKind::Elif;
                else if (word == "else") kind = TokenKind::Else;
                else if (word == "and") kind = TokenKind::And;
                else if (word == "or") kind = TokenKind::Or;
                else if (word == "not") kind = TokenKind::Not;
                else if (word == "while") kind = TokenKind::While;
                else if (word == "for") kind = TokenKind::For;
                else if (word == "in") kind = TokenKind::In;
                else if (word == "break") kind = TokenKind::Break;
                else if (word == "continue") kind = TokenKind::Continue;
                else if (word == "auto") kind = TokenKind::Auto;
                else if (word == "comptime") kind = TokenKind::Comptime;
                else if (word == "unsafe") kind = TokenKind::Unsafe;
                else if (word == "import") kind = TokenKind::Import;
                else if (word == "from") kind = TokenKind::From;
                else if (word == "as") kind = TokenKind::As;
                else if (word == "True") kind = TokenKind::True;
                else if (word == "False") kind = TokenKind::False;
                if (word == "class" || word == "async") {
                    throw DiagnosticError(DiagnosticKind::Parse,
                        "declaration or boundary not supported in the scalar bootstrap: " + std::string(word), {begin, offset});
                }
                emit(kind, begin, offset);
                continue;
            }
            if (std::isdigit(c) || (c == '.' && offset + 1 < source_.size() && std::isdigit(static_cast<unsigned char>(source_[offset + 1])))) {
                ++offset;
                while (offset < source_.size() && std::isdigit(static_cast<unsigned char>(source_[offset]))) ++offset;
                bool floating = c == '.';
                if (!floating && offset < source_.size() && source_[offset] == '.'
                        && (offset + 1 == source_.size() || source_[offset + 1] == 'e' || source_[offset + 1] == 'E'
                            || !std::isalpha(static_cast<unsigned char>(source_[offset + 1])))) {
                    floating = true;
                    ++offset;
                    while (offset < source_.size() && std::isdigit(static_cast<unsigned char>(source_[offset]))) ++offset;
                }
                if (offset < source_.size() && (source_[offset] == 'e' || source_[offset] == 'E')) {
                    floating = true;
                    ++offset;
                    if (offset < source_.size() && (source_[offset] == '+' || source_[offset] == '-')) ++offset;
                    const auto exponent = offset;
                    while (offset < source_.size() && std::isdigit(static_cast<unsigned char>(source_[offset]))) ++offset;
                    if (offset == exponent) throw DiagnosticError(DiagnosticKind::Lex, "floating exponent requires digits", {begin, offset});
                }
                emit(floating ? TokenKind::Float : TokenKind::Integer, begin, offset);
                continue;
            }
            if (c == '"' || c == '\'') {
                ++offset;
                bool closed = false;
                while (offset < source_.size() && source_[offset] != '\n' && source_[offset] != '\r') {
                    if (source_[offset] == c) {
                        ++offset;
                        closed = true;
                        break;
                    }
                    if (source_[offset] == '\\') {
                        ++offset;
                        if (offset == source_.size() || source_[offset] == '\n' || source_[offset] == '\r') break;
                    }
                    ++offset;
                }
                if (!closed) {
                    throw DiagnosticError(DiagnosticKind::Lex, c == '"' ? "unterminated string literal" : "unterminated char literal", {begin, offset});
                }
                emit(c == '"' ? TokenKind::String : TokenKind::Char, begin, offset);
                continue;
            }
            ++offset;
            TokenKind kind;
            switch (c) {
            case ':': kind = TokenKind::Colon; break;
            case ',': kind = TokenKind::Comma; break;
            case '(': kind = TokenKind::LParen; break;
            case ')': kind = TokenKind::RParen; break;
            case '@': kind = TokenKind::At; break;
            case '[': kind = TokenKind::LBracket; break;
            case ']': kind = TokenKind::RBracket; break;
            case '+': kind = TokenKind::Plus; break;
            case '.': kind = TokenKind::Dot; break;
            case '*': kind = TokenKind::Star; break;
            case '/':
                kind = TokenKind::Slash;
                if (offset < source_.size() && source_[offset] == '/') { ++offset; kind = TokenKind::FloorSlash; }
                break;
            case '%': kind = TokenKind::Percent; break;
            case '&': kind = TokenKind::Ampersand; break;
            case '|': kind = TokenKind::Pipe; break;
            case '^': kind = TokenKind::Caret; break;
            case '~': kind = TokenKind::Tilde; break;
            case '<':
                kind = TokenKind::Less;
                if (offset < source_.size() && source_[offset] == '=') { ++offset; kind = TokenKind::LessEqual; }
                else if (offset < source_.size() && source_[offset] == '<') { ++offset; kind = TokenKind::ShiftLeft; }
                break;
            case '>':
                kind = TokenKind::Greater;
                if (offset < source_.size() && source_[offset] == '=') { ++offset; kind = TokenKind::GreaterEqual; }
                else if (offset < source_.size() && source_[offset] == '>') { ++offset; kind = TokenKind::ShiftRight; }
                break;
            case '!':
                if (offset == source_.size() || source_[offset] != '=')
                    throw DiagnosticError(DiagnosticKind::Lex, "expected '=' after '!'; logical negation uses 'not'", {begin, offset});
                ++offset;
                kind = TokenKind::NotEqual;
                break;
            case '-':
                kind = TokenKind::Minus;
                if (offset < source_.size() && source_[offset] == '>') { ++offset; kind = TokenKind::Arrow; }
                break;
            case '=':
                kind = TokenKind::Equal;
                if (offset < source_.size() && source_[offset] == '=') { ++offset; kind = TokenKind::EqualEqual; }
                break;
            default:
                throw DiagnosticError(DiagnosticKind::Lex, "unsupported character", {begin, offset});
            }
            if (kind == TokenKind::LParen || kind == TokenKind::LBracket) delimiters.push_back({kind, {begin, offset}});
            else if (kind == TokenKind::RParen || kind == TokenKind::RBracket) {
                if (delimiters.empty() || delimiters.back().first != (kind == TokenKind::RParen ? TokenKind::LParen : TokenKind::LBracket))
                    throw DiagnosticError(DiagnosticKind::Lex, "unmatched closing delimiter", {begin, offset});
                delimiters.pop_back();
            }
            emit(kind, begin, offset);
        }
        const auto end = offset;
        if (offset < source_.size() && source_[offset] == '\r') ++offset;
        if (offset < source_.size() && source_[offset] == '\n') ++offset;
        if (delimiters.empty()) emit(TokenKind::Newline, end, offset);
    }
    if (!delimiters.empty()) throw DiagnosticError(DiagnosticKind::Lex, "unclosed delimiter", delimiters.back().second);
    while (indentation.size() > 1) {
        indentation.pop_back();
        emit(TokenKind::Dedent, offset, offset);
    }
    emit(TokenKind::Eof, offset, offset);
    return tokens;
}

}
