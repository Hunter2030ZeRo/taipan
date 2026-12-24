#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string_view>
#include <string>
#include <functional>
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
  I8, U8, I16, U16, U64,
  ISize, USize,
  Bool,
  Char,
  F32,
  F64,
  String,
  Buffer,
  Vec,
  Box,
  Mutex,
  RwLock,
  Function,
  Range,
  Struct,
  Enum,
  Optional,
  NoneValue,
  Pointer,
  Opaque,
  Array,
  Slice,
  Executor,
  Task,
  Proto,
  Void,
  HashMap,
  Set,
  Storage,

  // 이후 추가
  // Generic,
  // Pointer,
};

struct Type {
  TypeKind kind;
  std::vector<TypeId> parameters{};
  std::optional<TypeId> result{};
  std::string nominal_name{};
  std::vector<std::uint32_t> variant_sizes{};
  std::optional<std::uint64_t> array_length{};
  bool resource{};
  std::optional<AstFunctionId> releaser{};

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
    char_ = add(Type{TypeKind::Char});
    buffer_ = add(Type{TypeKind::Buffer});
    void_ = add(Type{TypeKind::Void});
    string_literal_ = add(Type{TypeKind::StringLiteral});
    f32_ = add(Type{TypeKind::F32});
    f64_ = add(Type{TypeKind::F64});
    string_ = add(Type{TypeKind::String});
    none_ = add(Type{TypeKind::NoneValue});
    i8_ = add(Type{TypeKind::I8}); u8_ = add(Type{TypeKind::U8});
    i16_ = add(Type{TypeKind::I16}); u16_ = add(Type{TypeKind::U16}); u64_ = add(Type{TypeKind::U64});
    executor_ = add(Type{TypeKind::Executor});
    isize_ = add(Type{TypeKind::ISize});
    usize_ = add(Type{TypeKind::USize});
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
  TypeId character() const noexcept { return char_; }
  TypeId buffer() const noexcept { return buffer_; }
  TypeId f32() const noexcept { return f32_; }
  TypeId f64() const noexcept { return f64_; }
  TypeId string() const noexcept { return string_; }
  TypeId none() const noexcept { return none_; }
  TypeId i8() const noexcept { return i8_; }
  TypeId u8() const noexcept { return u8_; }
  TypeId i16() const noexcept { return i16_; }
  TypeId u16() const noexcept { return u16_; }
  TypeId u64() const noexcept { return u64_; }
  TypeId isize() const noexcept { return isize_; }
  TypeId usize() const noexcept { return usize_; }
  TypeId executor() const noexcept { return executor_; }
  TypeId task_type(TypeId result) {
    const Type value{TypeKind::Task, {}, result, "Task[" + std::string(name(result)) + "]"};
    for (std::size_t i = 0; i < types_.size(); ++i)
      if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  bool is_scoped_handle(TypeId id) const {
    return get(id).kind == TypeKind::Executor || get(id).kind == TypeKind::Task;
  }
  bool is_task_result(TypeId id) const {
    return id.value < size() && (id == void_ || is_task_scalar(id));
  }
  // Only the descriptor crosses the task boundary for managed leaves.
  // libmemprove checks the actual access effects and the lifetime until join.
  bool is_task_capture(TypeId id) const {
    // A view over managed rows has the same owner and field paths as its
    // source vector. Keep other standalone Slice captures out of this rule.
    if (id.value < size() && get(id).kind == TypeKind::Slice) {
      const auto row = vector_base(get(id).parameters.front());
      return has_native(row) || contains_slice(row);
    }
    std::vector<std::uint8_t> state;
    const auto visit = [&](auto&& self, TypeId current) -> bool {
      if (current.value >= size()) return false;
      if (is_task_scalar(current) || is_storage(current) || current == string_) return true;
      const auto& type = get(current);
      if (type.kind != TypeKind::Struct || type.resource) return false;
      if (state.empty()) state.resize(size());
      auto& status = state[current.value];
      if (status) return status == 2;
      status = 1;
      for (const auto field : type.parameters)
        if (!self(self, field)) return false;
      status = 2;
      return true;
    };
    return visit(visit, id);
  }
  std::optional<TypeId> named_integer(std::string_view name) const {
    for (const auto id : {i8_, u8_, i16_, u16_, i32_, u32_, i64_, u64_, isize_, usize_})
      if (this->name(id) == name) return id;
    return {};
  }
  unsigned integer_width(TypeId id) const {
    switch (get(id).kind) {
    case TypeKind::I8: case TypeKind::U8: return 8;
    case TypeKind::I16: case TypeKind::U16: return 16;
    case TypeKind::I32: case TypeKind::U32: return 32;
    case TypeKind::I64: case TypeKind::U64: return 64;
    // All current targets are 64-bit. The backend checks the target data
    // layout before emitting code, independently of the compiler host.
    case TypeKind::ISize: case TypeKind::USize: return 64;
    default: return 0;
    }
  }
  bool integer_signed(TypeId id) const {
    return id == i8_ || id == i16_ || id == i32_ || id == i64_ || id == isize_;
  }
  TypeId pointer_type(TypeId element) {
    const Type value{TypeKind::Pointer, {element}, {}, std::string(name(element)) + "*"};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  bool is_float(TypeId id) const { return id == f32_ || id == f64_; }
  bool is_collection(TypeId id) const { return get(id).kind == TypeKind::HashMap || get(id).kind == TypeKind::Set; }
  bool is_hash_key(TypeId id) const { return is_integer(id) || id == boolean() || id == character() || id == string_; }
  bool is_map_value(TypeId id) const {
    return id == string_ || is_plain_data(id) || (get(id).kind == TypeKind::Enum && is_copy_value(id) && !contains_slice(id));
  }
  TypeId collection_type(TypeId key, std::optional<TypeId> element) {
    Type value{element ? TypeKind::HashMap : TypeKind::Set, {key}, {}, std::string(element ? "HashMap[" : "Set[") + std::string(name(key))};
    if (element) {
      value.parameters.push_back(*element);
      value.nominal_name += ", " + std::string(name(*element));
    }
    value.nominal_name += "]";
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  // Both sequences have a stable owning handle and an initialized prefix.
  // Only Vec may grow implicitly. Storage exposes exact capacity changes.
  bool is_element_storage(TypeId id) const { return get(id).kind == TypeKind::Storage; }
  bool is_vec(TypeId id) const { return get(id).kind == TypeKind::Vec || is_element_storage(id); }
  bool is_box(TypeId id) const { return get(id).kind == TypeKind::Box; }
  bool is_lock(TypeId id) const { return get(id).kind == TypeKind::Mutex || get(id).kind == TypeKind::RwLock; }
  // These owners keep their data outside the descriptor passed by value.
  // Inline arrays instead need a frame-local snapshot when sliced.
  bool is_view_storage(TypeId id) const { return id == buffer_ || is_vec(id); }
  std::optional<TypeId> slice_element(TypeId id) const {
    if (id == buffer_) return u8();
    const auto& shape = get(id);
    if (is_vec(id) || shape.kind == TypeKind::Array || shape.kind == TypeKind::Slice)
      return shape.parameters.front();
    return {};
  }
  bool is_owned_storage(TypeId id) const { return id == buffer_ || is_vec(id) || is_box(id); }
  bool is_storage(TypeId id) const { return is_owned_storage(id) || is_lock(id) || is_collection(id); }
  bool owns_children(TypeId id) const {
    return is_box(id) && is_resource(get(id).parameters.front());
  }
  // A Box is a layout boundary. The payload can contain independently
  // movable storage. A direct Vec payload tracks its own row loans and drops.
  bool is_box_payload(TypeId id) const {
    std::vector<bool> visited(size());
    std::function<bool(TypeId)> visit = [&](TypeId current) {
      if (visited[current.value]) return true;
      visited[current.value] = true;
      const auto& t = get(current);
      if (current != id && restricted_vector(current)) return false;
      if (is_numeric(current) || current == bool_ || current == char_ || current == buffer_ || is_vec(current)) return true;
      if (t.resource || (!is_box(current) && !is_sum(current) && t.kind != TypeKind::Struct && t.kind != TypeKind::Array)) return false;
      for (auto child : t.parameters) if (!visit(child)) return false;
      return true;
    };
    return visit(id);
  }
  // Vec is an indirection boundary. Walk only inline fields here so that
  // recursive declarations do not recurse through another container.
  bool has_inline_field(TypeId id, bool native) const {
    const auto& t = get(id);
    if (t.resource) return native;
    if (t.kind == TypeKind::Slice) return !native;
    if (t.kind != TypeKind::Struct && !is_sum(id)) return false;
    for (auto field : t.parameters) if (has_inline_field(field, native)) return true;
    return false;
  }
  bool has_native(TypeId id) const { return has_inline_field(id, true); }
  // A nested sequence retains the policy of its innermost element.
  TypeId vector_base(TypeId id) const {
    while (is_vec(id)) id = get(id).parameters.front();
    return id;
  }
  bool native_vector(TypeId id) const {
    return is_vec(id) && has_native(vector_base(id));
  }
  bool restricted_vector(TypeId id) const {
    return is_vec(id) && (native_vector(id) || contains_slice(id));
  }
  bool wraps_vector(TypeId id) const {
    return (is_box(id) || is_lock(id)) && is_vec(get(id).parameters.front());
  }
  bool contains_slice(TypeId id) const {
    if (wraps_vector(id)) return contains_slice(get(id).parameters.front());
    if (is_vec(id)) return has_inline_field(vector_base(id), false);
    const auto& t = get(id);
    if (t.kind == TypeKind::Slice) return true;
    if (t.kind != TypeKind::Struct && t.kind != TypeKind::Array && !is_sum(id)) return false;
    for (auto field : t.parameters) if (contains_slice(field)) return true;
    return false;
  }
  bool is_buffer_array(TypeId id) const {
    const auto& t = get(id);
    return t.kind == TypeKind::Array && t.parameters.front() == buffer_;
  }
  // A native child vector moves as one handle. A vector of plain views
  // can be cloned, retaining the same field-wise backing dependencies.
  bool is_vector_element(TypeId id) const {
    const auto& t = get(id);
    if (is_vec(id)) return true;
    if (id == string_ || id == buffer_) return true;
    if (is_box(id)) return !owns_children(id);
    if (is_sum(id)) {
      if (contains_slice(id) || has_native(id)) return false;
      for (auto field : t.parameters)
        if (restricted_vector(field) || (field != none_ && !is_vector_element(field))) return false;
      return true;
    }
    if (t.kind != TypeKind::Struct) return is_plain_data(id);
    if (t.resource) return true;
    for (auto field : t.parameters) {
      if (is_buffer_array(field) || get(field).kind == TypeKind::Slice) continue;
      if (is_sum(field) && is_copy_value(field) && !contains_slice(field)) continue;
      if (restricted_vector(field) || !is_vector_element(field)) return false;
    }
    return true;
  }
  bool is_lock_payload(TypeId id) const {
    return (is_owned_storage(id) && !owns_children(id)) || is_plain_data(id);
  }
  TypeId lock_type(TypeId element, bool readers) {
    const Type value{readers ? TypeKind::RwLock : TypeKind::Mutex, {element}, {},
                     std::string(readers ? "RwLock[" : "Mutex[") + std::string(name(element)) + "]"};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  TypeId box_type(TypeId element) {
    const Type value{TypeKind::Box, {element}, {}, "Box[" + std::string(name(element)) + "]"};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  TypeId vec_type(TypeId element, bool storage = false) {
    const Type value{storage ? TypeKind::Storage : TypeKind::Vec, {element}, {},
                     (storage ? "Storage[" : "Vec[") + std::string(name(element)) + "]"};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  TypeId slice_type(TypeId element) {
    const Type value{TypeKind::Slice, {element}, {}, "Slice[" + std::string(name(element)) + "]"};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  TypeId array_type(TypeId element, std::uint64_t length) {
    Type value{TypeKind::Array, {element}, {}, "Array[" + std::string(name(element)) + "," + std::to_string(length) + "]"};
    value.array_length = length;
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(std::move(value));
  }
  bool is_numeric(TypeId id) const { return is_integer(id) || is_float(id); }
  bool is_resource(TypeId id) const {
    return contains_resource(id, false);
  }
  bool has_mutable_resource(TypeId id) const {
    return contains_resource(id, true);
  }
  bool is_sum(TypeId id) const { return get(id).kind == TypeKind::Enum || get(id).kind == TypeKind::Optional; }
  std::uint32_t variant_offset(TypeId id, std::uint32_t variant) const {
    std::uint32_t offset = 0;
    for (std::uint32_t i = 0; i < variant; ++i) offset += get(id).variant_sizes.at(i);
    return offset;
  }
  TypeId optional_type(TypeId element) {
    if (get(element).kind == TypeKind::Optional || element == none_) return element;
    const Type value{TypeKind::Optional, {element}, {}, "Optional[" + std::string(name(element)) + "]", {0, 1}};
    for (std::size_t i = 0; i < types_.size(); ++i) if (types_[i] == value) return TypeId{static_cast<std::uint32_t>(i)};
    return add(value);
  }
  void set_variants(TypeId id, std::vector<TypeId> fields, std::vector<std::uint32_t> sizes) {
    get_mutable(id).parameters = std::move(fields);
    get_mutable(id).variant_sizes = std::move(sizes);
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
    case TypeKind::I8: return "i8";
    case TypeKind::U8: return "u8";
    case TypeKind::I16: return "i16";
    case TypeKind::U16: return "u16";
    case TypeKind::U64: return "u64";
    case TypeKind::ISize: return "isize";
    case TypeKind::USize: return "usize";

    case TypeKind::Bool:
      return "bool";
    case TypeKind::Char: return "char";
    case TypeKind::Buffer:
      return "Buffer";
    case TypeKind::F32: return "f32";
    case TypeKind::F64: return "f64";
    case TypeKind::String: return "str";
    case TypeKind::NoneValue: return "None";
    case TypeKind::Function:
      return "function";
    case TypeKind::Range:
      return "<range>";
    case TypeKind::Executor:
      return "Executor";
    case TypeKind::Task:
      return get(id).nominal_name;
    case TypeKind::Struct:
    case TypeKind::Proto:
    case TypeKind::Enum:
    case TypeKind::Optional:
    case TypeKind::Pointer:
    case TypeKind::Opaque:
    case TypeKind::Array:
    case TypeKind::Slice:
    case TypeKind::HashMap:
    case TypeKind::Set:
    case TypeKind::Storage:
    case TypeKind::Vec:
    case TypeKind::Box:
    case TypeKind::Mutex:
    case TypeKind::RwLock:
      return get(id).nominal_name;
    case TypeKind::Void:
      return "None";
    }

    return "<unknown>";
  }

  [[nodiscard]]
  bool is_integer(TypeId id) const {
    return integer_width(id) != 0;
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

  TypeId range_type(TypeId element) {
    const Type type{TypeKind::Range, {element}};
    for (std::size_t i = 0; i < types_.size(); ++i)
      if (types_[i] == type) return TypeId{static_cast<std::uint32_t>(i)};
    return add(type);
  }
  TypeId nominal_type(TypeKind kind, std::string name) {
    return add(Type{kind, {}, {}, std::move(name)});
  }
  void set_fields(TypeId type, std::vector<TypeId> fields) {
    types_.at(type.value).parameters = std::move(fields);
  }
  void mark_resource(TypeId id) { get_mutable(id).resource = true; }
  void set_releaser(TypeId id, AstFunctionId function) { get_mutable(id).releaser = function; }
  std::size_t size() const { return types_.size(); }
  bool is_copy_value(TypeId id) const { return copyable(id, false); }
  // Raw memory operations must not duplicate pointer provenance or ownership.
  bool is_plain_data(TypeId id) const { return copyable(id, true); }
  bool has_plain_layout(TypeId id) const {
    return get(id).kind == TypeKind::Pointer || is_plain_data(id);
  }
private:
  bool copyable(TypeId id, bool plain_only) const {
    std::vector<unsigned> state(types_.size());
    std::function<bool(TypeId)> visit = [&](TypeId value) {
      if (is_numeric(value) || value == boolean() || value == character()) return true;
      if (value == none_ || get(value).kind == TypeKind::Pointer || get(value).kind == TypeKind::Slice) return !plain_only;
      const auto& type = get(value);
      if (type.resource) return false;
      if ((type.kind != TypeKind::Struct && type.kind != TypeKind::Array && (plain_only || !is_sum(value))) || state[value.value] == 1) return false;
      if (state[value.value] == 2) return true;
      state[value.value] = 1;
      for (const auto field : type.parameters)
        if (!visit(field)) return false;
      state[value.value] = 2;
      return true;
    };
    return visit(id);
  }
  bool is_task_scalar(TypeId id) const {
    return is_numeric(id) || id == bool_ || id == char_;
  }
  bool contains_resource(TypeId id, bool mutable_only) const {
    std::vector<bool> visited(types_.size());
    std::function<bool(TypeId)> visit = [&](TypeId current) {
      const auto& value = get(current);
      if (is_storage(current) || value.resource || (!mutable_only && current == string_)) return true;
      if (visited[current.value]) return false;
      visited[current.value] = true;
      if (value.kind == TypeKind::Struct || value.kind == TypeKind::Array || value.kind == TypeKind::Enum || value.kind == TypeKind::Optional)
        for (const auto field : value.parameters) if (visit(field)) return true;
      return false;
    };
    return visit(id);
  }
  Type& get_mutable(TypeId id) { return types_.at(id.value); }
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
  TypeId char_{};
  TypeId buffer_{};
  TypeId void_{};
  TypeId f32_{}, f64_{}, string_{};
  TypeId none_{};
  TypeId i8_{}, u8_{}, i16_{}, u16_{}, u64_{};
  TypeId isize_{}, usize_{};
  TypeId executor_{};
};

} // namespace taipan
