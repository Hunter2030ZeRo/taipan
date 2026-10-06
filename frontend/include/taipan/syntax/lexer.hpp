#pragma once

#include <string_view>
#include <vector>
#include "taipan/syntax/token.hpp"

namespace taipan {

class Lexer {
public:
    explicit Lexer(std::string_view source) : source_(source) {}
    [[nodiscard]] std::vector<Token> lex() const;
private:
    std::string_view source_;
};

}
