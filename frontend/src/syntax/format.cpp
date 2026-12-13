#include "taipan/tools.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <set>

namespace taipan {
namespace {
bool operation(TokenKind kind) {
    return kind == TokenKind::Equal || is_comparison(kind) || kind == TokenKind::Arrow
        || kind == TokenKind::Plus
        || kind == TokenKind::Minus || kind == TokenKind::Star || kind == TokenKind::Slash
        || kind == TokenKind::FloorSlash || kind == TokenKind::Percent || kind == TokenKind::Ampersand
        || kind == TokenKind::Pipe || kind == TokenKind::Caret || kind == TokenKind::Tilde
        || kind == TokenKind::ShiftLeft || kind == TokenKind::ShiftRight;
}
bool keyword(TokenKind kind) {
    return kind == TokenKind::Try || kind == TokenKind::Return || kind == TokenKind::If || kind == TokenKind::Elif
        || kind == TokenKind::While || kind == TokenKind::And || kind == TokenKind::Or
        || kind == TokenKind::Not || kind == TokenKind::In || kind == TokenKind::Is
        || kind == TokenKind::Match || kind == TokenKind::Case;
}
bool unary(const std::vector<Token>& tokens, std::size_t index, const std::set<std::size_t>& type_stars) {
    if (type_stars.contains(tokens[index].span.start)) return false;
    if (tokens[index].kind == TokenKind::Star || tokens[index].kind == TokenKind::Ampersand) {
        if (!index) return true;
        const auto previous = tokens[index - 1].kind;
        return operation(previous) || keyword(previous) || previous == TokenKind::LParen || previous == TokenKind::Comma;
    }
    if (tokens[index].kind == TokenKind::Tilde) return true;
    if (tokens[index].kind != TokenKind::Minus) return false;
    if (!index) return true;
    const auto previous = tokens[index - 1].kind;
    return operation(previous) || keyword(previous) || previous == TokenKind::LParen
        || previous == TokenKind::Comma || previous == TokenKind::Colon || previous == TokenKind::LBracket;
}
std::string line_text(const std::vector<Token>& tokens, const std::set<std::size_t>& type_stars,
                      const std::set<std::size_t>& bound_colons, bool with_header) {
    std::string result;
    unsigned parentheses = 0, brackets = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const auto kind = tokens[i].kind;
        if (i) {
            const auto previous = tokens[i - 1].kind;
            bool space = true;
            if (kind == TokenKind::Comma || kind == TokenKind::Colon || kind == TokenKind::RParen
                    || kind == TokenKind::RBracket || kind == TokenKind::Dot) space = false;
            else if (type_stars.contains(tokens[i].span.start)) space = false;
            else if (previous == TokenKind::LParen || previous == TokenKind::LBracket
                    || previous == TokenKind::Dot || previous == TokenKind::At) space = false;
            else if (kind == TokenKind::LParen) space = (i == 1 && with_header) || keyword(previous) || previous == TokenKind::Colon
                || (operation(previous) && !unary(tokens, i - 1, type_stars)
                    && !(parentheses && previous == TokenKind::Equal));
            else if (kind == TokenKind::LBracket) space = operation(previous) || keyword(previous) || previous == TokenKind::Comma || previous == TokenKind::Colon;
            else if (brackets && previous == TokenKind::Colon && !bound_colons.contains(tokens[i - 1].span.start)) space = false;
            else if (parentheses && (kind == TokenKind::Equal || previous == TokenKind::Equal)) space = false;
            else if (unary(tokens, i - 1, type_stars)) space = false;
            if (space) result += ' ';
        }
        result += tokens[i].text;
        if (kind == TokenKind::LParen) ++parentheses;
        if (kind == TokenKind::RParen && parentheses) --parentheses;
        if (kind == TokenKind::LBracket) ++brackets;
        if (kind == TokenKind::RBracket && brackets) --brackets;
    }
    return result;
}
}

std::string format_source(std::string_view source) {
    const auto lexed = Lexer(source).lex_with_trivia();
    const auto ast = Parser(lexed.tokens).parse();
    std::set<std::size_t> type_stars, bound_colons, with_headers;
    std::function<void(const AstNamedType&)> type = [&](const AstNamedType& named) {
        for (const auto& argument : named.arguments) type(argument);
        // Only the trailing stars belong to a pointer type. A value
        // argument or an array extent can contain ordinary multiplication.
        auto remaining = named.pointers;
        if (!remaining) return;
        for (auto it = lexed.tokens.rbegin(); it != lexed.tokens.rend() && remaining; ++it) {
            if (it->span.end > named.span.end || it->kind != TokenKind::Star) continue;
            type_stars.insert(it->span.start);
            --remaining;
        }
    };
    auto generics = [&](const auto& parameters) {
        for (const auto& parameter : parameters) if (parameter.bound) {
            type(*parameter.bound);
            for (const auto& token : lexed.tokens)
                if (token.kind == TokenKind::Colon && token.span.start >= parameter.span.end && token.span.end <= parameter.bound->span.start) bound_colons.insert(token.span.start);
        }
    };
    auto function = [&](const AstFunction& function) {
        type(function.return_type); generics(function.generics);
        for (const auto& parameter : function.parameters) type(parameter.type);
    };
    for (const auto& value : ast.functions()) function(value);
    for (const auto& value : ast.structures()) { generics(value.generics); for (const auto& field : value.fields) type(field.type); }
    for (const auto& value : ast.enums()) { generics(value.generics); for (const auto& variant : value.variants) for (const auto& field : variant.fields) type(field.type); }
    for (const auto& value : ast.protocols()) { generics(value.generics); for (const auto& requirement : value.requirements) function(requirement); }
    for (const auto& value : ast.statements()) {
        if (const auto* variable = std::get_if<AstVariableStmt>(&value.kind)) type(variable->type);
        if (std::holds_alternative<AstWithStmt>(value.kind)) with_headers.insert(value.span.start);
    }
    for (const auto& value : ast.expressions()) if (const auto* application = std::get_if<AstTypeApplyExpr>(&value.kind))
        for (const auto& argument : application->arguments) type(argument);
    struct Line {
        std::size_t begin, end;
        unsigned depth{}, width{};
        std::vector<Token> tokens;
        std::string comment;
    };
    std::vector<Line> lines;
    std::size_t begin = 0;
    for (std::size_t i = 0; i < source.size(); ++i) {
        if (source[i] != '\r' && source[i] != '\n') continue;
        lines.push_back({begin, i, 0, 0, {}, {}});
        if (source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n') ++i;
        begin = i + 1;
    }
    if (begin < source.size()) lines.push_back({begin, source.size(), 0, 0, {}, {}});
    if (lines.empty()) return {};
    auto line_at = [&](std::size_t offset) -> Line& {
        auto iterator = std::upper_bound(lines.begin(), lines.end(), offset,
            [](std::size_t position, const Line& line) { return position < line.begin; });
        return *std::prev(iterator);
    };
    unsigned depth = 0, continuation = 0;
    for (const auto& token : lexed.tokens) {
        if (token.kind == TokenKind::Indent) ++depth;
        else if (token.kind == TokenKind::Dedent) --depth;
        else if (token.kind != TokenKind::Newline && token.kind != TokenKind::Eof) {
            auto& line = line_at(token.span.start);
            if (line.tokens.empty()) line.depth = depth + continuation - ((token.kind == TokenKind::RParen || token.kind == TokenKind::RBracket) && continuation ? 1 : 0);
            line.tokens.push_back(token);
            if (token.kind == TokenKind::LParen || token.kind == TokenKind::LBracket) ++continuation;
            else if (token.kind == TokenKind::RParen || token.kind == TokenKind::RBracket) --continuation;
        }
    }
    for (const auto& trivia : lexed.trivia) {
        if (trivia.kind != TriviaKind::Comment) continue;
        auto& line = line_at(trivia.span.start);
        line.comment = std::string(source.substr(trivia.span.start, trivia.span.end - trivia.span.start));
        while (!line.comment.empty() && (line.comment.back() == ' ' || line.comment.back() == '\t')) line.comment.pop_back();
    }
    for (auto& line : lines) {
        for (auto i = line.begin; i < line.end && (source[i] == ' ' || source[i] == '\t'); ++i)
            line.width = source[i] == '\t' ? (line.width / 8 + 1) * 8 : line.width + 1;
    }
    std::map<unsigned, std::vector<std::size_t>> code_lines;
    for (std::size_t i = 0; i < lines.size(); ++i)
        if (!lines[i].tokens.empty()) code_lines[lines[i].width].push_back(i);
    std::string result;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        if (line.tokens.empty() && !line.comment.empty() && line.width) {
            auto distance = std::numeric_limits<std::size_t>::max();
            if (const auto found = code_lines.find(line.width); found != code_lines.end()) {
                const auto next = std::lower_bound(found->second.begin(), found->second.end(), i);
                if (next != found->second.end()) { distance = *next - i; line.depth = lines[*next].depth; }
                if (next != found->second.begin()) {
                    const auto previous = *std::prev(next);
                    if (i - previous <= distance) { distance = i - previous; line.depth = lines[previous].depth; }
                }
            }
            if (distance == std::numeric_limits<std::size_t>::max()) line.depth = (line.width + 3) / 4;
        }
        if (!line.tokens.empty() || !line.comment.empty()) result.append(line.depth * 4, ' ');
        result += line_text(line.tokens, type_stars, bound_colons,
                            !line.tokens.empty() && with_headers.contains(line.tokens.front().span.start));
        if (!line.comment.empty()) {
            if (!line.tokens.empty()) result += "  ";
            result += line.comment;
        }
        result += '\n';
    }
    const auto after = Lexer(result).lex();
    if (after.size() != lexed.tokens.size())
        throw DiagnosticError(DiagnosticKind::Internal, "formatter changed token structure", {});
    for (std::size_t i = 0; i < after.size(); ++i) {
        const auto kind = after[i].kind;
        if (kind != lexed.tokens[i].kind || (kind != TokenKind::Indent && kind != TokenKind::Dedent
                && kind != TokenKind::Newline && after[i].text != lexed.tokens[i].text))
            throw DiagnosticError(DiagnosticKind::Internal, "formatter changed source meaning", lexed.tokens[i].span);
    }
    return result;
}
}
