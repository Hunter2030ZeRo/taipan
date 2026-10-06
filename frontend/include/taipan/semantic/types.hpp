#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "taipan/support/ids.hpp"

namespace taipan {

enum class TypeKind {
  IntegerLiteral,
  StringLiteral,

  I32,
  I64,
  U32,
  Bool,
  Function,
  Void,

  // 이후 추가
  // Generic,
  // Slice,
  // Pointer,
};

struct Type {
  TypeKind kind;
  std::vector<TypeId> parameters{};
  std::optional<TypeId> result{};

  auto operator<=>(const Type &) const = default;
};

class TypeStore {
public:
  TypeStore() {
    integer_literal_ = add(Type{TypeKind::IntegerLiteral});
    i32_ = add(Type{TypeKind::I32});
    i64_ = add(Type{TypeKind::I64});
    u32_ = add(Type{TypeKind::U32});
    bool_ = add(Type{TypeKind::Bool});
    void_ = add(Type{TypeKind::Void});
    string_literal_ = add(Type{TypeKind::StringLiteral});
  }

  [[nodiscard]]
  TypeId integer_literal() const noexcept {
    return integer_literal_;
  }

  [[nodiscard]]
  TypeId string_literal() const noexcept {
    return string_literal_;
  }

  [[nodiscard]]
  TypeId i32() const noexcept {
    return i32_;
  }

  [[nodiscard]]
  TypeId i64() const noexcept {
    return i64_;
  }

  [[nodiscard]]
  TypeId u32() const noexcept {
    return u32_;
  }

  [[nodiscard]]
  TypeId boolean() const noexcept {
    return bool_;
  }

  [[nodiscard]]
  TypeId void_type() const noexcept {
    return void_;
  }

  [[nodiscard]]
  const Type &get(TypeId id) const {
    return types_.at(id.value);
  }

  [[nodiscard]]
  std::string_view name(TypeId id) const {
    switch (get(id).kind) {
    case TypeKind::IntegerLiteral:
      return "<integer literal>";
    case TypeKind::StringLiteral:
      return "<string literal>";

    case TypeKind::I32:
      return "i32";

    case TypeKind::I64:
      return "i64";

    case TypeKind::U32:
      return "u32";

    case TypeKind::Bool:
      return "bool";
    case TypeKind::Function:
      return "function";
    case TypeKind::Void:
      return "None";
    }

    return "<unknown>";
  }

  [[nodiscard]]
  bool is_integer(TypeId id) const {
    switch (get(id).kind) {
    case TypeKind::I32:
    case TypeKind::I64:
    case TypeKind::U32:
      return true;

    default:
      return false;
    }
  }

  [[nodiscard]]
  TypeId function_type(std::vector<TypeId> parameters, TypeId result) {
    const Type type{TypeKind::Function, std::move(parameters), result};
    for (std::size_t i = 0; i < types_.size(); ++i) {
      if (types_[i] == type)
        return TypeId{static_cast<std::uint32_t>(i)};
    }
    return add(type);
  }

private:
  TypeId add(Type type) {
    TypeId id{static_cast<std::uint32_t>(types_.size())};

    types_.push_back(type);
    return id;
  }

  std::vector<Type> types_;

  TypeId integer_literal_{};
  TypeId string_literal_{};
  TypeId i32_{};
  TypeId i64_{};
  TypeId u32_{};
  TypeId bool_{};
  TypeId void_{};
};

} // namespace taipan
