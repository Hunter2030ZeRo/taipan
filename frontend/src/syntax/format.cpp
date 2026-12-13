#include "taipan/tools.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <functional>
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
bool unary(const std::vector<Token>& tokens, std::size_t index) {
    const auto kind = tokens[index].kind;
    if (kind == TokenKind::Tilde) return true;
    if (kind != TokenKind::Minus && kind != TokenKind::Star && kind != TokenKind::Ampersand) return false;
    if (!index) return true;
    const auto previous = tokens[index - 1].kind;
    return operation(previous) || keyword(previous) || previous == TokenKind::LParen
        || previous == TokenKind::Comma || previous == TokenKind::Colon || previous == TokenKind::LBracket
        || previous == TokenKind::Newline || previous == TokenKind::Indent || previous == TokenKind::Dedent;
}

bool needs_space(const std::vector<Token>& tokens, std::size_t i, bool in_call, bool after_slice_colon,
                 const std::set<std::size_t>& type_stars, const std::set<std::size_t>& with_headers) {
    const auto kind = tokens[i].kind;
    const auto previous = tokens[i - 1].kind;
    if (kind == TokenKind::Comma || kind == TokenKind::Colon || kind == TokenKind::RParen
        || kind == TokenKind::RBracket || type_stars.contains(tokens[i].span.start)) return false;
    // Joining "1 .exp" or "1 ._x" would turn the integer into a float.
    if (kind == TokenKind::Dot) return previous == TokenKind::Integer && i + 1 < tokens.size()
        && tokens[i + 1].text.find_first_of("eE_") == 0;
    if (previous == TokenKind::LParen || previous == TokenKind::LBracket || previous == TokenKind::Dot
        || previous == TokenKind::At || after_slice_colon) return false;
    if (in_call && (kind == TokenKind::Equal || previous == TokenKind::Equal)) return false;
    if (!type_stars.contains(tokens[i - 1].span.start) && unary(tokens, i - 1)) return false;
    if (kind == TokenKind::LParen || kind == TokenKind::LBracket)
        return with_headers.contains(tokens[i - 1].span.start) || keyword(previous) || operation(previous)
            || previous == TokenKind::Colon || previous == TokenKind::Comma;
    return true;
}
}

std::string format_source(std::string_view source) {
    const auto lexed = Lexer(source).lex_with_trivia();
    const auto& tokens = lexed.tokens;
    const auto ast = Parser(tokens).parse();
    auto token_at = [&](std::size_t offset) {
        return std::lower_bound(tokens.begin(), tokens.end(), offset,
            [](const Token& token, std::size_t position) { return token.span.start < position; });
    };
    std::set<std::size_t> type_stars, bound_colons, with_headers;
    std::function<void(const AstNamedType&)> type = [&](const AstNamedType& named) {
        for (const auto& argument : named.arguments) type(argument);
        // Only the trailing stars belong to a pointer type. A value
        // argument or an array extent can contain ordinary multiplication.
        if (!named.pointers) return;
        auto end = token_at(named.span.end);
        for (auto remaining = named.pointers; remaining && end != tokens.begin(); --remaining)
            type_stars.insert((--end)->span.start);
    };
    auto generics = [&](const auto& parameters) {
        for (const auto& parameter : parameters) if (parameter.bound) {
            type(*parameter.bound);
            const auto colon = token_at(parameter.span.end);
            if (colon != tokens.end() && colon->kind == TokenKind::Colon) bound_colons.insert(colon->span.start);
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
    // Follow logical tokens across physical line breaks. A wrapped argument
    // still belongs to the call, and an operator at column one can be binary.
    auto trivia = lexed.trivia.begin();
    std::size_t next = 0;
    std::vector<std::size_t> indentation{0};
    unsigned parentheses = 0, brackets = 0;
    bool pending_blank = false, after_header = false, lambda = false, after_slice_colon = false;
    std::string result;
    for (std::size_t begin = 0; begin < source.size();) {
        const auto newline = source.find_first_of("\r\n", begin);
        const auto end = newline == std::string_view::npos ? source.size() : newline;
        std::size_t width = 0;
        for (auto i = begin; i < end && (source[i] == ' ' || source[i] == '\t'); ++i)
            width = source[i] == '\t' ? (width / 8 + 1) * 8 : width + 1;
        begin = end;
        if (begin < source.size() && source[begin] == '\r') ++begin;
        if (begin < source.size() && source[begin] == '\n') ++begin;

        std::string_view comment;
        while (trivia != lexed.trivia.end() && trivia->span.start < end) {
            if (trivia->kind == TriviaKind::Comment) {
                comment = source.substr(trivia->span.start, trivia->span.end - trivia->span.start);
                while (comment.ends_with(' ') || comment.ends_with('\t')) comment.remove_suffix(1);
            }
            ++trivia;
        }
        while (next < tokens.size() && tokens[next].span.start < end) {
            if (tokens[next].kind == TokenKind::Indent) indentation.push_back(width);
            else if (tokens[next].kind == TokenKind::Dedent) indentation.pop_back();
            else if (tokens[next].kind != TokenKind::Newline) break;
            ++next;
        }
        const auto first = next;
        while (next < tokens.size() && tokens[next].span.start < end) ++next;
        if (first == next && comment.empty()) {
            pending_blank = !result.empty();
            continue;
        }
        if (pending_blank) result += '\n';
        pending_blank = false;

        auto depth = indentation.size() - 1 + parentheses + brackets;
        if (first == next && !parentheses && !brackets) {
            // Comments have no indentation tokens. Use the current block
            // stack, including a body whose first statement is still ahead.
            const auto level = std::lower_bound(indentation.begin(), indentation.end(), width);
            if (level != indentation.end()) depth = level - indentation.begin();
            else if (after_header) ++depth;
        } else if (first != next && (tokens[first].kind == TokenKind::RParen || tokens[first].kind == TokenKind::RBracket)) {
            --depth;
        }
        result.append(depth * 4, ' ');
        for (auto i = first; i < next; ++i) {
            const auto& token = tokens[i];
            if (i != first && needs_space(tokens, i, parentheses != 0, after_slice_colon, type_stars, with_headers))
                result += ' ';
            result += token.text;
            after_slice_colon = token.kind == TokenKind::Colon && brackets && !lambda && !bound_colons.contains(token.span.start);
            if (token.kind == TokenKind::Lambda) lambda = true;
            if (token.kind == TokenKind::Colon) lambda = false;
            if (token.kind == TokenKind::LParen) ++parentheses;
            if (token.kind == TokenKind::RParen) --parentheses;
            if (token.kind == TokenKind::LBracket) ++brackets;
            if (token.kind == TokenKind::RBracket) --brackets;
        }
        if (first != next) after_header = tokens[next - 1].kind == TokenKind::Colon;
        if (!comment.empty()) {
            if (first != next) result += "  ";
            result += comment;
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
