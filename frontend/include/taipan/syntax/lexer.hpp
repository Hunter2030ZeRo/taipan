#pragma once

#include <string_view>
#include <vector>
#include "taipan/syntax/token.hpp"

namespace taipan {

enum class TriviaKind { Whitespace, Comment };
struct Trivia { TriviaKind kind; Span span; };
struct LexedSource {
    std::vector<Token> tokens;
    std::vector<Trivia> trivia;
};

class Lexer {
public:
    explicit Lexer(std::string_view source) : source_(source) {}
    [[nodiscard]] std::vector<Token> lex() const;
    [[nodiscard]] LexedSource lex_with_trivia() const;
private:
    std::string_view source_;
};

}
