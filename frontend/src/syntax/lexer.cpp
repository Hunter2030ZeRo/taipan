#include "taipan/syntax/lexer.hpp"

#include <cctype>
#include <string>
#include "taipan/support/diagnostic.hpp"

namespace taipan {

std::vector<Token> Lexer::lex() const {
    std::vector<Token> tokens;
    std::vector<std::size_t> indentation{0};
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
        if (width > indentation.back()) {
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
                else if (word == "return") kind = TokenKind::Return;
                else if (word == "if") kind = TokenKind::If;
                else if (word == "else") kind = TokenKind::Else;
                else if (word == "True") kind = TokenKind::True;
                else if (word == "False") kind = TokenKind::False;
                if (word == "class" || word == "struct" || word == "proto" ||
                    word == "comptime" || word == "unsafe" || word == "async") {
                    throw DiagnosticError(DiagnosticKind::Parse,
                        "declaration or boundary not supported in the scalar bootstrap: " + std::string(word), {begin, offset});
                }
                emit(kind, begin, offset);
                continue;
            }
            if (std::isdigit(c)) {
                ++offset;
                while (offset < source_.size() && std::isdigit(static_cast<unsigned char>(source_[offset]))) ++offset;
                emit(TokenKind::Integer, begin, offset);
                continue;
            }
            if (c == '"') {
                ++offset;
                bool closed = false;
                while (offset < source_.size() && source_[offset] != '\n' && source_[offset] != '\r') {
                    if (source_[offset] == '"') {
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
                    throw DiagnosticError(DiagnosticKind::Lex, "unterminated string literal", {begin, offset});
                }
                emit(TokenKind::String, begin, offset);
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
            case '*': kind = TokenKind::Star; break;
            case '/': kind = TokenKind::Slash; break;
            case '<': kind = TokenKind::Less; break;
            case '>': kind = TokenKind::Greater; break;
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
            emit(kind, begin, offset);
        }
        const auto end = offset;
        if (offset < source_.size() && source_[offset] == '\r') ++offset;
        if (offset < source_.size() && source_[offset] == '\n') ++offset;
        emit(TokenKind::Newline, end, offset);
    }
    while (indentation.size() > 1) {
        indentation.pop_back();
        emit(TokenKind::Dedent, offset, offset);
    }
    emit(TokenKind::Eof, offset, offset);
    return tokens;
}

}
