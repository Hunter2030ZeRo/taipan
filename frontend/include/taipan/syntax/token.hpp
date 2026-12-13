#pragma once

#include <string>

#include "taipan/support/span.hpp"

namespace taipan {

enum class TokenKind {
  Def,
  Lambda,
  Try,
  Struct,
  Proto,
  Enum,
  Match,
  Case,
  None,
  Is,
  Return,
  If,
  Elif,
  Else,
  And,
  Or,
  Not,
  While,
  For,
  In,
  Break,
  Continue,
  Auto,
  Comptime,
  Unsafe,
  Import,
  From,
  As,

  True,
  False,

  Identifier,
  Integer,
  Float,
  String,
  Char,

  Colon,
  Arrow,
  Equal,
  EqualEqual,
  NotEqual,

  Plus,
  Minus,
  Star,
  Slash,
  FloorSlash,
  Percent,
  Ampersand,
  Pipe,
  Caret,
  Tilde,
  ShiftLeft,
  ShiftRight,

  Less,
  Greater,
  LessEqual,
  GreaterEqual,

  Comma,
  Dot,
  LParen,
  RParen,
  At,
  LBracket,
  RBracket,

  Newline,
  Indent,
  Dedent,

  Eof,
};

inline constexpr bool is_comparison(TokenKind kind) {
  return kind == TokenKind::Less || kind == TokenKind::Greater ||
         kind == TokenKind::EqualEqual || kind == TokenKind::NotEqual ||
         kind == TokenKind::LessEqual || kind == TokenKind::GreaterEqual;
}

struct Token {
  TokenKind kind;
  std::string text;
  Span span;
};

} // namespace taipan
