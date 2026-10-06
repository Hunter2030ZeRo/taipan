#include "taipan/frontend.hpp"

#include <utility>
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/semantic.hpp"

namespace taipan {

FrontendResult analyze_source(std::string_view source) {
    auto ast = Parser(Lexer(source).lex()).parse();
    auto semantics = Semantic(ast).analyze();
    return {std::move(ast), std::move(semantics)};
}

}
