#pragma once

#include <string>

#include "taipan/support/span.hpp"

namespace taipan {

enum class TokenKind {
  Def,
  Return,
  If,
  Else,

  True,
  False,

  Identifier,
  Integer,
  String,

  Colon,
  Arrow,
  Equal,
  EqualEqual,

  Plus,
  Minus,
  Star,
  Slash,

  Less,
  Greater,

  Comma,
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

struct Token {
  TokenKind kind;
  std::string text;
  Span span;
};

} // namespace taipan
