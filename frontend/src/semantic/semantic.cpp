#include "taipan/semantic/semantic.hpp"
#include "alloc.hpp"
#include "sync.hpp"
#include "collections.hpp"
#include "concurrent.hpp"
#include "time.hpp"

#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/ast.hpp"
#include <limits>
#include <functional>
#include <algorithm>
#include <type_traits>
#include "taipan/support/utf8.h"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/prelude.hpp"
#include "taipan/support/integer.h"

namespace taipan {

void Semantic::check_import_alias(std::string_view name, Span span) const {
  for (const auto& source : ast_.imports) if (name == source.alias)
    throw DiagnosticError(DiagnosticKind::Semantic, "import alias cannot be shadowed: " + std::string(name), span);
}

void Semantic::check_guard_rebind(SymbolId symbol, Span span) const {
  if (read_guards_.contains(symbol))
    throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", span);
}

TypeId Semantic::resolve_type(const AstNamedType &type) {
  if (type.pointers) {
    auto element = type;
    --element.pointers;
    const auto target = resolve_type(element);
    if (model_.types.contains_slice(target))
      throw DiagnosticError(DiagnosticKind::Semantic, "pointer target Slice awaits escape contracts", type.span);
    if (target == model_.types.void_type() || model_.types.is_resource(target))
      throw DiagnosticError(DiagnosticKind::Semantic, "pointer target must currently be a concrete value type", type.span);
    return model_.types.pointer_type(target);
  }
  if (const auto found = foreign_types_.find(type.name); found != foreign_types_.end()) return found->second;
  for (const auto& alias : ast_.foreign_types) if (alias.name == type.name) {
    if (!resolving_foreign_types_.insert(type.name).second)
      throw DiagnosticError(DiagnosticKind::Semantic, "recursive foreign type alias: " + type.name, type.span);
    AstNamedType target{alias.type, type.span};
    while (!target.name.empty() && target.name.back() == '*') { target.name.pop_back(); ++target.pointers; }
    auto result = TypeId{};
    if (alias.type.empty()) {
      const auto identity = alias.identity.empty() ? alias.name : alias.identity;
      if (const auto found = foreign_opaque_types_.find(identity); found != foreign_opaque_types_.end()) result = found->second;
      else {
        result = model_.types.nominal_type(TypeKind::Opaque, type.name);
        foreign_opaque_types_.emplace(identity, result);
      }
    } else result = resolve_type(target);
    resolving_foreign_types_.erase(type.name);
    foreign_types_.emplace(type.name, result);
    return result;
  }
  if (generics_)
    if (const auto instance = generics_->type(type)) return resolve_type(AstNamedType{*instance, type.span});
  if (collections::is_collection(type.name)) {
    const bool map = type.name == collections::map.symbol;
    if (type.arguments.size() != (map ? 2u : 1u))
      throw DiagnosticError(DiagnosticKind::Semantic, map ? "expected HashMap[K, V]" : "expected Set[K]", type.span);
    const auto key = resolve_type(type.arguments.front());
    if (!model_.types.is_hash_key(key))
      throw DiagnosticError(DiagnosticKind::Semantic, "hash keys require an integer, bool, char or str", type.span);
    std::optional<TypeId> element;
    if (map) {
      element = resolve_type(type.arguments.back());
      if (!model_.types.is_map_value(*element))
        throw DiagnosticError(DiagnosticKind::Semantic, "HashMap values require plain data, a copyable enum or str", type.span);
    }
    return model_.types.collection_type(key, element);
  }
  if (sync::is_lock(type.name)) {
    if (type.arguments.size() != 1)
      throw DiagnosticError(DiagnosticKind::Semantic, "lock requires exactly one element type", type.span);
    const auto element = resolve_type(type.arguments.front());
    if (!model_.types.is_lock_payload(element))
      throw DiagnosticError(DiagnosticKind::Semantic, "lock requires plain data, Buffer, Vec or Box", type.span);
    return model_.types.lock_type(element, type.name == sync::rwlock.symbol);
  }
  if (type.name == alloc::box.symbol) {
    if (type.arguments.size() != 1)
      throw DiagnosticError(DiagnosticKind::Semantic, "Box requires exactly one element type", type.span);
    const auto element = resolve_type(type.arguments.front());
    if (!model_.types.is_box_payload(element))
      throw DiagnosticError(DiagnosticKind::Semantic, "Box requires a plain data element or supported owned storage", type.span);
    return model_.types.box_type(element);
  }
  if (type.name == "Vec" || type.name == alloc::storage.symbol) {
    if (type.arguments.size() != 1)
      throw DiagnosticError(DiagnosticKind::Semantic, type.name == "Vec" ? "Vec requires exactly one element type"
          : "Storage requires exactly one element type", type.span);
    const auto element = resolve_type(type.arguments.front());
    if (element != model_.types.string() && !model_.types.is_owned_storage(element)) {
      const auto kind = model_.types.get(element).kind;
      if (!model_.types.is_numeric(element) && element != model_.types.boolean() && element != model_.types.character()
          && kind != TypeKind::Array && kind != TypeKind::Struct && !model_.types.is_sum(element))
        throw DiagnosticError(DiagnosticKind::Semantic, "Vec elements require numbers, bool, char, str, Buffer, Box, Vec or plain values", type.span);
      if (!model_.types.is_vector_element(element))
        throw DiagnosticError(DiagnosticKind::Semantic, "Vec elements containing managed fields are not supported", type.span);
    }
    if (model_.types.owns_children(element))
      throw DiagnosticError(DiagnosticKind::Semantic, "Vec cannot copy a Box with managed children", type.span);
    return model_.types.vec_type(element, type.name == alloc::storage.symbol);
  }
  if (type.name == "Array") {
    if (type.arguments.size() != 1 || !type.array_length)
      throw DiagnosticError(DiagnosticKind::Semantic, "Array requires an element type and literal length", type.span);
    const auto element = resolve_type(type.arguments.front());
    array_element_type(element, type.span);
    return model_.types.array_type(element, *type.array_length);
  }
  if (type.name == "Slice") {
    if (type.arguments.size() != 1) throw DiagnosticError(DiagnosticKind::Semantic, "Slice requires exactly one element type", type.span);
    const auto element = resolve_type(type.arguments.front());
    if (!model_.types.is_vector_element(element))
      throw DiagnosticError(DiagnosticKind::Semantic, "Slice elements require supported Array or Vec elements", type.span);
    return model_.types.slice_type(element);
  }
  if (type.name == "Optional") {
    if (type.arguments.size() != 1) throw DiagnosticError(DiagnosticKind::Semantic, "Optional requires exactly one type argument", type.span);
    const auto& argument = type.arguments.front();
    const auto element = argument.name == "None" && argument.arguments.empty() ? model_.types.none() : resolve_type(argument);
    if (model_.types.is_lock(element))
      throw DiagnosticError(DiagnosticKind::Semantic, "Optional lock handles are not supported", type.span);
    if (model_.types.get(element).kind == TypeKind::Slice)
      throw DiagnosticError(DiagnosticKind::Semantic, "Slice in Optional awaits aggregate lifetime contracts", type.span);
    if (element == model_.types.void_type() || model_.types.get(element).kind == TypeKind::Pointer)
      throw DiagnosticError(DiagnosticKind::Semantic, "Optional requires a value or managed resource", type.span);
    return model_.types.optional_type(element);
  }
  if (!type.arguments.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "type arguments require a generic type", type.span);
  if (type.name == "auto")
    throw DiagnosticError(DiagnosticKind::Semantic,
                          "auto is only allowed for initialized local variables", type.span);
  if (const auto integer = model_.types.named_integer(type.name)) return *integer;
  if (type.name == "i32")
    return model_.types.i32();
  if (type.name == "f32") return model_.types.f32();
  if (type.name == "f64") return model_.types.f64();
  if (type.name == "char") return model_.types.character();
  if (type.name == "str") return model_.types.string();
  if (type.name == "i64")
    return model_.types.i64();
  if (type.name == "u32")
    return model_.types.u32();
  if (type.name == "bool")
    return model_.types.boolean();
  if (type.name == "Buffer") return model_.types.buffer();
  if (type.name == "None")
    return model_.types.void_type();
  if (const auto found = enum_names_.find(type.name); found != enum_names_.end()) return model_.enums[found->second.value].type;
  if (type.name == "Self" && self_type_) return *self_type_;
  if (const auto found = struct_names_.find(type.name); found != struct_names_.end())
    return model_.structures[found->second.value].type;
  if (proto_names_.contains(type.name))
    throw DiagnosticError(DiagnosticKind::Semantic, "proto is a contract, not a concrete value type: " + type.name, type.span);
  for (const auto& declaration : ast_.foreign_unsupported) if (declaration.name == type.name)
    throw DiagnosticError(DiagnosticKind::Semantic, "unsupported foreign declaration " + type.name + ": " + declaration.reason, type.span);
  throw DiagnosticError(DiagnosticKind::Semantic, "unknown type: " + type.name,
                        type.span);
}

void Semantic::require_type(TypeId actual, TypeId expected, Span span) const {
  if (actual != expected) {
    throw DiagnosticError(DiagnosticKind::Semantic,
                          "expected " +
                              std::string(model_.types.name(expected)) +
                              ", got " + std::string(model_.types.name(actual)),
                          span);
  }
}

void Semantic::check_runtime_symbols(Span span) const {
  for (const auto& [name, function] : functions_) {
    const auto& declaration = ast_.function(function.id);
    const std::string_view symbol = declaration.foreign ? declaration.foreign->symbol : name;
    if (symbol.starts_with("__taipan_vec_") || symbol.starts_with("__taipan_sync_") || symbol.starts_with("__taipan_alloc_") || symbol.starts_with("__taipan_stats_") || symbol.starts_with("__taipan_io_")
        || symbol.starts_with("__taipan_fs_") || symbol.starts_with("__taipan_path_")
        || symbol.starts_with("__taipan_random_") || symbol.starts_with("__taipan_time_") || symbol == "__taipan_sleep_ms")
      throw DiagnosticError(DiagnosticKind::Semantic, "runtime symbol conflicts with user function: " + std::string(symbol), span);
    if (symbol.starts_with("__taipan_char_") || symbol.starts_with("__taipan_str_") || symbol.starts_with("__taipan_int_") || symbol.starts_with("__taipan_parse_") || symbol.starts_with("__taipan_array_") || symbol.starts_with("__taipan_slice_") || symbol.starts_with("__taipan_task_") || symbol.starts_with("__taipan_executor_") || symbol == "__taipan_check_shift")
      throw DiagnosticError(DiagnosticKind::Semantic, "runtime symbol conflicts with user function: " + std::string(symbol), span);
    for (const auto* runtime : {"__taipan_print", "__taipan_assert", "__taipan_builtin_error", "__taipan_builtin_empty", "__taipan_check_range_step", "__taipan_buffer_alloc", "__taipan_buffer_free", "__taipan_buffer_read", "__taipan_buffer_write"})
      if (symbol == runtime) throw DiagnosticError(DiagnosticKind::Semantic, "runtime symbol conflicts with user function: " + std::string(symbol), span);
  }
}

TypeId Semantic::literal_context(AstExprId id) const {
  const auto& kind = ast_.expr(id).kind;
  if (std::holds_alternative<AstFloatExpr>(kind)) return model_.types.f64();
  if (const auto* unary = std::get_if<AstNegateExpr>(&kind)) return literal_context(unary->operand);
  if (const auto* unary = std::get_if<AstBitNotExpr>(&kind)) return literal_context(unary->operand);
  if (const auto* binary = std::get_if<AstBinaryExpr>(&kind))
    if (literal_context(binary->lhs) == model_.types.f64() || literal_context(binary->rhs) == model_.types.f64()) return model_.types.f64();
  return model_.types.i64();
}

namespace {
struct StringMethod {
  BuiltinId builtin;
  TypeId result;
};

std::optional<StringMethod> string_method(std::string_view name, TypeStore& types) {
  if (name == "split") return StringMethod{BuiltinId::StringSplit, types.vec_type(types.string())};
  if (name == "rsplit") return StringMethod{BuiltinId::StringRSplit, types.vec_type(types.string())};
  if (name == "splitlines") return StringMethod{BuiltinId::StringSplitLines, types.vec_type(types.string())};
  if (name == "join") return StringMethod{BuiltinId::StringJoin, types.string()};
  if (name == "rfind") return StringMethod{BuiltinId::StringRFind, types.i64()};
  if (name == "find") return StringMethod{BuiltinId::StringFind, types.i64()};
  if (name == "count") return StringMethod{BuiltinId::StringCount, types.i64()};
  if (name == "startswith") return StringMethod{BuiltinId::StringStartsWith, types.boolean()};
  if (name == "endswith") return StringMethod{BuiltinId::StringEndsWith, types.boolean()};
  if (name == "isalpha") return StringMethod{BuiltinId::StringIsAlpha, types.boolean()};
  if (name == "isalnum") return StringMethod{BuiltinId::StringIsAlnum, types.boolean()};
  if (name == "isascii") return StringMethod{BuiltinId::StringIsAscii, types.boolean()};
  if (name == "isdecimal") return StringMethod{BuiltinId::StringIsDecimal, types.boolean()};
  if (name == "isdigit") return StringMethod{BuiltinId::StringIsDigit, types.boolean()};
  if (name == "isnumeric") return StringMethod{BuiltinId::StringIsNumeric, types.boolean()};
  if (name == "isspace") return StringMethod{BuiltinId::StringIsSpace, types.boolean()};
  if (name == "islower") return StringMethod{BuiltinId::StringIsLower, types.boolean()};
  if (name == "isupper") return StringMethod{BuiltinId::StringIsUpper, types.boolean()};
  if (name == "istitle") return StringMethod{BuiltinId::StringIsTitle, types.boolean()};
  if (name == "isprintable") return StringMethod{BuiltinId::StringIsPrintable, types.boolean()};
  if (name == "casefold") return StringMethod{BuiltinId::StringCasefold, types.string()};
  if (name == "upper") return StringMethod{BuiltinId::StringUpper, types.string()};
  if (name == "lower") return StringMethod{BuiltinId::StringLower, types.string()};
  if (name == "strip") return StringMethod{BuiltinId::StringStrip, types.string()};
  if (name == "lstrip") return StringMethod{BuiltinId::StringLStrip, types.string()};
  if (name == "rstrip") return StringMethod{BuiltinId::StringRStrip, types.string()};
  if (name == "replace" || name == "remove") return StringMethod{BuiltinId::StringReplace, types.string()};
  return {};
}
}

std::optional<BuiltinId> Semantic::layout_query(AstExprId callee) const {
  const auto* applied = std::get_if<AstTypeApplyExpr>(&ast_.expr(callee).kind);
  if (!applied) return {};
  const auto* name = std::get_if<AstNameExpr>(&ast_.expr(applied->object).kind);
  const auto builtin = name ? find_builtin(name->name) : std::nullopt;
  if (builtin == BuiltinId::MemSizeOf || builtin == BuiltinId::MemAlignOf) return builtin;
  return {};
}

std::optional<std::pair<BuiltinId, TypeId>> Semantic::pointer_constructor(AstExprId callee) {
  const auto* applied = std::get_if<AstTypeApplyExpr>(&ast_.expr(callee).kind);
  if (!applied) return {};
  const auto* name = std::get_if<AstNameExpr>(&ast_.expr(applied->object).kind);
  if (!name) return {};
  const auto op = find_builtin(name->name);
  if (op != BuiltinId::PtrNull && op != BuiltinId::AllocAllocate) return {};
  const bool allocate = op == BuiltinId::AllocAllocate;
  if (applied->arguments.size() != 1)
    throw DiagnosticError(DiagnosticKind::Semantic, allocate ? "alloc.allocate[T] requires exactly one element type"
        : "core.ptr.null[T]() requires exactly one pointee type", ast_.expr(callee).span);
  auto pointer = applied->arguments.front();
  ++pointer.pointers;
  const auto result = resolve_type(pointer);
  if (allocate && !model_.types.is_plain_data(model_.types.get(result).parameters.front()))
    throw DiagnosticError(DiagnosticKind::Semantic, "alloc.allocate requires plain data", ast_.expr(callee).span);
  return std::pair{*op, result};
}

std::optional<TypeId> Semantic::storage_constructor(AstExprId callee) {
  if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(callee).kind); name && sync::is_lock(name->name))
    throw DiagnosticError(DiagnosticKind::Semantic, "lock requires exactly one element type", ast_.expr(callee).span);
  if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(callee).kind); name && name->name == alloc::storage.symbol)
    throw DiagnosticError(DiagnosticKind::Semantic, "Storage requires exactly one element type", ast_.expr(callee).span);
  if (const auto* name = std::get_if<AstNameExpr>(&ast_.expr(callee).kind); name && name->name == alloc::box.symbol)
    throw DiagnosticError(DiagnosticKind::Semantic, "Box requires exactly one element type", ast_.expr(callee).span);
  const auto* applied = std::get_if<AstTypeApplyExpr>(&ast_.expr(callee).kind);
  if (!applied) return {};
  const auto* name = std::get_if<AstNameExpr>(&ast_.expr(applied->object).kind);
  if (!name || (name->name != "Vec" && name->name != alloc::storage.symbol && name->name != alloc::box.symbol && !sync::is_lock(name->name) && !collections::is_collection(name->name)) || locals_.contains(name->name)) return {};
  return resolve_type({name->name, ast_.expr(callee).span, applied->arguments});
}

std::optional<TypeId> Semantic::known_type(AstExprId id) {
  specialize(id);
  const auto &expr = ast_.expr(id);
  if (expr.constant_type) return resolve_type(*expr.constant_type);
  if (const auto* propagation = std::get_if<AstPropagateExpr>(&expr.kind)) {
    const auto result = known_type(propagation->operand);
    if (result && is_result(*result)) return model_.types.get(*result).parameters.front();
    return {};
  }
  if (const auto* pointer = std::get_if<AstAddressExpr>(&expr.kind)) {
    const auto target = known_type(pointer->operand);
    if (target) return model_.types.pointer_type(*target);
  }
  if (const auto* pointer = std::get_if<AstDereferenceExpr>(&expr.kind)) {
    const auto type = known_type(pointer->operand);
    if (type && (model_.types.is_box(*type) || model_.types.get(*type).kind == TypeKind::Pointer))
      return model_.types.get(*type).parameters.front();
  }
  if (std::holds_alternative<AstNoneExpr>(expr.kind)) return model_.types.none();
  if (std::holds_alternative<AstIsNoneExpr>(expr.kind)) return model_.types.boolean();
  if (const auto constructor = enum_constructor(id)) return constructor->type;
  if (std::holds_alternative<AstCharExpr>(expr.kind)) return model_.types.character();
  if (std::holds_alternative<AstStringExpr>(expr.kind))
    return model_.types.string_literal();
  if (std::holds_alternative<AstBoolExpr>(expr.kind))
    return model_.types.boolean();
  if (std::holds_alternative<AstNotExpr>(expr.kind))
    return model_.types.boolean();
  if (const auto* unary = std::get_if<AstNegateExpr>(&expr.kind)) return known_type(unary->operand);
  if (const auto* unary = std::get_if<AstBitNotExpr>(&expr.kind)) return known_type(unary->operand);
  if (const auto* array = std::get_if<AstArrayExpr>(&expr.kind)) {
    if (array->elements.empty()) return {};
    return array_literal_type(*array, expr.span);
  }
  if (const auto* index = std::get_if<AstIndexExpr>(&expr.kind)) {
    const auto owner = known_type(index->object);
    if (owner && follows(*owner, "Indexable")) return sequence_method(*owner, "get").return_type;
    if (owner && model_.types.get(*owner).kind == TypeKind::HashMap) return model_.types.get(*owner).parameters.back();
    if (owner && (model_.types.get(*owner).kind == TypeKind::Array || model_.types.get(*owner).kind == TypeKind::Slice || model_.types.is_vec(*owner))) return model_.types.get(*owner).parameters.front();
    return model_.types.string();
  }
  if (const auto* slice = std::get_if<AstSliceExpr>(&expr.kind)) {
    const auto owner = known_type(slice->object);
    if (owner) if (const auto element = model_.types.slice_element(*owner))
      return model_.types.slice_type(*element);
    return model_.types.string();
  }
  if (const auto *name = std::get_if<AstNameExpr>(&expr.kind)) {
    if (const auto found = locals_.find(name->name); found != locals_.end())
      return narrowed_.contains(found->second.id) ? narrowed_.at(found->second.id) : found->second.type;
  }
  if (const auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
    const auto owner = known_type(member->object);
    if (owner) {
      if (const auto found = struct_types_.find(*owner); found != struct_types_.end())
        for (const auto& field : model_.structures[found->second.value].fields)
          if (field.name == member->name) return field.type;
    }
  }
  if (const auto *call = std::get_if<AstCallExpr>(&expr.kind)) {
    if (layout_query(call->callee)) return model_.types.usize();
    if (const auto pointer = pointer_constructor(call->callee)) return pointer->second;
    if (const auto storage = storage_constructor(call->callee)) return storage;
    if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(call->callee).kind)) {
      const auto owner = known_type(member->object);
      if (owner && model_.types.get(*owner).kind == TypeKind::Task && member->name == "join")
        return model_.types.get(*owner).result;
      if (owner == model_.types.string() || owner == model_.types.string_literal()) {
        if (const auto method = string_method(member->name, model_.types)) return method->result;
      }
      if (owner && model_.types.is_collection(*owner)) {
        if (member->name == "get" && model_.types.get(*owner).kind == TypeKind::HashMap)
          return model_.types.optional_type(model_.types.get(*owner).parameters.back());
        if (member->name == "contains" || member->name == "remove") return model_.types.boolean();
        if (member->name == "add") return model_.types.void_type();
        return {};
      }
      if (owner && model_.types.is_vec(*owner)) {
        if (model_.types.is_element_storage(*owner)) {
          if (member->name == "capacity") return model_.types.i64();
          if (member->name == "take") return model_.types.get(*owner).parameters.front();
          return model_.types.void_type();
        }
        return vector_method(*owner, member->name, expr.span).return_type;
      }
      if (owner == model_.types.buffer()) {
        if (member->name == "read") return model_.types.u32();
        if (member->name == "write") return model_.types.void_type();
        if (member->name == "length") return model_.types.i64();
      } else if (const auto* function = member_function(*member)) return function->return_type;
    }
    if (const auto *name =
            std::get_if<AstNameExpr>(&ast_.expr(call->callee).kind)) {
      if (!locals_.contains(name->name)) {
        if (const auto found = struct_names_.find(name->name); found != struct_names_.end())
          return model_.structures[found->second.value].type;
        if (const auto found = functions_.find(name->name);
            found != functions_.end())
          return found->second.return_type;
        if (concurrent::is_constructor(name->name)) return task_call_type(name->name, *call);
        if (const auto builtin = find_builtin(name->name))
          return builtin_type(*builtin, name->name, *call);
      }
    }
  }
  if (const auto *binary = std::get_if<AstBinaryExpr>(&expr.kind)) {
    if (is_comparison(binary->op) || binary->op == BinaryOp::And ||
        binary->op == BinaryOp::Or)
      return model_.types.boolean();
    const auto lhs = known_type(binary->lhs), rhs = known_type(binary->rhs);
    if (binary->op == BinaryOp::ShiftLeft || binary->op == BinaryOp::ShiftRight) return lhs;
    if (binary->op == BinaryOp::Divide) {
      const auto operand = lhs ? lhs : rhs;
      if ((operand && model_.types.is_integer(*operand)) || (!operand && literal_context(id) == model_.types.i64()))
        return model_.types.f64();
    }
    if (lhs == model_.types.string_literal() || lhs == model_.types.string()
        || rhs == model_.types.string_literal() || rhs == model_.types.string()) return model_.types.string();
    return lhs ? lhs : rhs;
  }
  return {};
}

TypeId Semantic::expression(AstExprId id, std::optional<TypeId> expected) {
  specialize(id, expected);
  const auto &expr = ast_.expr(id);
  if (std::holds_alternative<AstLambdaExpr>(expr.kind))
    throw DiagnosticError(DiagnosticKind::Semantic, "lambda must be called directly", expr.span);
  if (expected && model_.types.get(*expected).kind == TypeKind::Optional) {
    const auto known = known_type(id);
    if (!known || model_.types.get(*known).kind != TypeKind::Optional) {
      const auto element = model_.types.get(*expected).parameters.front();
      (void)expression(id, known == model_.types.none() ? model_.types.none() : element);
      model_.optional_promotions.insert_or_assign(id, *expected);
      return *expected;
    }
  }
  if (expr.constant_type) {
    const auto concrete = resolve_type(*expr.constant_type);
    if (expected) require_type(concrete, *expected, expr.span);
    expected = concrete;
    if (concrete == model_.types.buffer() && std::holds_alternative<AstStringExpr>(expr.kind)) {
      check_runtime_symbols(expr.span);
      model_.expressions.emplace(id, ExpressionInfo{concrete, {}, {}});
      return concrete;
    }
    if (const auto* fields = std::get_if<AstArrayExpr>(&expr.kind)) {
      const auto kind = model_.types.get(concrete).kind;
      if (model_.types.is_vec(concrete) || kind == TypeKind::Optional) {
        const auto element = model_.types.get(concrete).parameters.front();
        if (model_.types.is_vec(concrete)) check_runtime_symbols(expr.span);
        else model_.enum_constructors.emplace(id, EnumConstructInfo{concrete, fields->elements.empty() ? 0u : 1u});
        for (auto field : fields->elements) expression(field, element);
        model_.expressions.emplace(id, ExpressionInfo{concrete, {}, {}});
        return concrete;
      }
    }
  }
  if (const auto constructor = enum_constructor(id)) {
    const auto type = construct_enum(id, *constructor);
    if (expected) require_type(type, *expected, expr.span);
    return type;
  }
  std::optional<SymbolId> symbol;
  TypeId type;
  if (const auto* propagation = std::get_if<AstPropagateExpr>(&expr.kind)) {
    const auto input = expression(propagation->operand, known_type(propagation->operand));
    if (!is_result(input))
      throw DiagnosticError(DiagnosticKind::Semantic, "error propagation requires a Result[T, E] operand", expr.span);
    if (!is_result(function_return_))
      throw DiagnosticError(DiagnosticKind::Semantic, "error propagation requires a function returning Result[T, E]", expr.span);
    const auto& fields = model_.types.get(input).parameters;
    if (fields.at(1) != model_.types.get(function_return_).parameters.at(1))
      throw DiagnosticError(DiagnosticKind::Semantic, "propagated error type must match the function's Result error type", expr.span);
    type = fields.front();
  } else if (const auto* pointer = std::get_if<AstAddressExpr>(&expr.kind)) {
    if (!unsafe_depth_) throw DiagnosticError(DiagnosticKind::Semantic, "address-of requires unsafe", expr.span);
    const auto target = expression(pointer->operand);
    if (model_.types.contains_slice(target)) throw DiagnosticError(DiagnosticKind::Semantic, "Slice addresses await escape contracts", expr.span);
    if (!model_.types.is_copy_value(target)) throw DiagnosticError(DiagnosticKind::Semantic, "address-of currently requires a value type", expr.span);
    const auto place = field_place(pointer->operand);
    if (place && read_guards_.contains(place->root))
      throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", expr.span);
    if (place) for (const auto& [name, local] : locals_) {
      (void)name;
      if (local.id == place->root && model_.types.is_resource(local.type))
        throw DiagnosticError(DiagnosticKind::Semantic, "resource representation addresses are not exposed", expr.span);
    }
    if (!place || model_.narrowed_reads.contains(pointer->operand))
      throw DiagnosticError(DiagnosticKind::Semantic, "address-of requires a stable local, parameter or struct field", expr.span);
    model_.addresses.emplace(id, *place);
    type = model_.types.pointer_type(target);
  } else if (const auto* pointer = std::get_if<AstDereferenceExpr>(&expr.kind)) {
    const auto known = known_type(pointer->operand);
    if (!unsafe_depth_ && (!known || !model_.types.is_box(*known)))
      throw DiagnosticError(DiagnosticKind::Semantic, "raw pointer dereference requires unsafe", expr.span);
    const auto source = expression(pointer->operand, known.value_or(literal_context(pointer->operand)));
    if (!model_.types.is_box(source) && model_.types.get(source).kind != TypeKind::Pointer)
      throw DiagnosticError(DiagnosticKind::Semantic, "dereference requires a pointer or Box", expr.span);
    type = model_.types.get(source).parameters.front();
    if (model_.types.get(type).kind == TypeKind::Opaque)
      throw DiagnosticError(DiagnosticKind::Semantic, "opaque foreign type cannot be dereferenced", expr.span);
  } else if (std::holds_alternative<AstNoneExpr>(expr.kind)) {
    type = model_.types.none();
  } else if (const auto* test = std::get_if<AstIsNoneExpr>(&expr.kind)) {
    (void)expression(test->operand, known_type(test->operand));
    type = model_.types.boolean();
  } else if (const auto *integer = std::get_if<AstIntegerExpr>(&expr.kind)) {
    if (!expected || !model_.types.is_numeric(*expected)) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "integer literal requires an integer type context",
                            expr.span);
    }
    type = *expected;
    if (model_.types.is_integer(type)) model_.integer_literals.insert_or_assign(id, parse_integer(*integer, type, expr.span));
  } else if (std::holds_alternative<AstFloatExpr>(expr.kind)) {
    type = expected && model_.types.is_float(*expected) ? *expected : model_.types.f64();
  } else if (const auto* literal = std::get_if<AstCharExpr>(&expr.kind)) {
    if (!taipan_unicode_scalar_valid(literal->value))
      throw DiagnosticError(DiagnosticKind::Semantic, "char requires a Unicode scalar value", expr.span);
    type = model_.types.character();
  } else if (const auto* literal = std::get_if<AstStringExpr>(&expr.kind)) {
    type = expected == model_.types.string() ? model_.types.string() : model_.types.string_literal();
    if (type == model_.types.string()) {
      std::size_t offset = 0;
      std::uint32_t point;
      while (offset < literal->value.size())
        if (!taipan_utf8_next(literal->value.data(), literal->value.size(), &offset, &point))
          throw DiagnosticError(DiagnosticKind::Semantic, "str requires valid UTF-8 Unicode scalar values", expr.span);
      check_runtime_symbols(expr.span);
    }
  } else if (const auto* unary = std::get_if<AstBitNotExpr>(&expr.kind)) {
    type = known_type(unary->operand).value_or(expected.value_or(model_.types.i64()));
    if (!model_.types.is_integer(type)) throw DiagnosticError(DiagnosticKind::Semantic, "bitwise inversion requires an integer", expr.span);
    expression(unary->operand, type);
  } else if (const auto* unary = std::get_if<AstNegateExpr>(&expr.kind)) {
    type = known_type(unary->operand).value_or(expected.value_or(literal_context(unary->operand)));
    if (!model_.types.is_numeric(type)) throw DiagnosticError(DiagnosticKind::Semantic, "negation requires a numeric value", expr.span);
    expression(unary->operand, type);
    if (model_.types.is_integer(type)) check_runtime_symbols(expr.span);
  } else if (const auto* array = std::get_if<AstArrayExpr>(&expr.kind)) {
    type = expected && model_.types.get(*expected).kind == TypeKind::Array ? *expected : array_literal_type(*array, expr.span);
    const auto& shape = model_.types.get(type);
    if (*shape.array_length != array->elements.size()) throw DiagnosticError(DiagnosticKind::Semantic, "array literal length does not match Array type", expr.span);
    const auto element = shape.parameters.front();
    for (const auto value : array->elements) expression(value, element);
  } else if (const auto* index = std::get_if<AstIndexExpr>(&expr.kind);
             index && known_type(index->object) && struct_types_.contains(*known_type(index->object))) {
    if (!follows(*known_type(index->object), "Indexable"))
      throw DiagnosticError(DiagnosticKind::Semantic, "indexed read requires @follows(Indexable[T])", expr.span);
    const auto owner = *known_type(index->object);
    if (follows(owner, "MutableIndexable")) {
      if (auto field = prelude::sequence_field(ast_, ast_.structure(struct_types_.at(owner)))) {
        if (auto key = known_type(index->index)) require_type(*key, model_.types.i64(), ast_.expr(index->index).span);
        generics_->project_index(id, std::move(*field));
        return expression(id, expected);
      }
    }
    return expression(generics_->sequence_call(id, index->object, "get", {index->index}), expected);
  } else if (const auto* index = std::get_if<AstIndexExpr>(&expr.kind);
             index && known_type(index->object) && model_.types.is_collection(*known_type(index->object))) {
    const auto owner = *known_type(index->object);
    if (model_.types.get(owner).kind != TypeKind::HashMap)
      throw DiagnosticError(DiagnosticKind::Semantic, "Set does not support indexing; use contains(key)", expr.span);
    expression(index->object, owner);
    expression(index->index, model_.types.get(owner).parameters.front());
    type = model_.types.get(owner).parameters.back();
    check_runtime_symbols(expr.span);
  } else if (const auto* index = std::get_if<AstIndexExpr>(&expr.kind);
             index && known_type(index->object) && (model_.types.get(*known_type(index->object)).kind == TypeKind::Array || model_.types.get(*known_type(index->object)).kind == TypeKind::Slice || model_.types.is_vec(*known_type(index->object)))) {
    array_index(index->object, index->index);
    type = model_.types.get(model_.expressions.at(index->object).type).parameters.front();
  } else if (std::holds_alternative<AstIndexExpr>(expr.kind) || std::holds_alternative<AstSliceExpr>(expr.kind)) {
    const auto* index = std::get_if<AstIndexExpr>(&expr.kind);
    const auto* slice = std::get_if<AstSliceExpr>(&expr.kind);
    if (slice) {
      const auto owner = known_type(slice->object);
      if (owner && model_.types.slice_element(*owner)) {
        expression(slice->object, owner);
        for (const auto item : {slice->start, slice->stop, slice->step}) if (item) expression(*item, model_.types.i64());
        if (slice->step) if (const auto constant = constant_integer(*slice->step); constant && constant->bits == 0)
          throw DiagnosticError(DiagnosticKind::Semantic, "slice step must not be zero", ast_.expr(*slice->step).span);
        type = model_.types.slice_type(*model_.types.slice_element(*owner));
        check_runtime_symbols(expr.span);
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        if (expected) require_type(type, *expected, expr.span);
        return type;
      }
    }
    expression(index ? index->object : slice->object, model_.types.string());
    if (index) expression(index->index, model_.types.i64());
    else for (const auto item : {slice->start, slice->stop, slice->step})
      if (item) expression(*item, model_.types.i64());
    if (slice && slice->step)
      if (std::holds_alternative<AstIntegerExpr>(ast_.expr(*slice->step).kind) && model_.integer_literals.at(*slice->step) == 0)
        throw DiagnosticError(DiagnosticKind::Semantic, "str slice step must not be zero", ast_.expr(*slice->step).span);
    type = model_.types.string();
    check_runtime_symbols(expr.span);
    model_.expressions.emplace(id, ExpressionInfo{type, {}, {}, index ? BuiltinId::StringIndex : BuiltinId::StringSlice});
  } else if (std::holds_alternative<AstBoolExpr>(expr.kind)) {
    type = model_.types.boolean();
  } else if (const auto *name = std::get_if<AstNameExpr>(&expr.kind)) {
    for (const auto& declaration : ast_.foreign_unsupported) if (declaration.name == name->name)
      throw DiagnosticError(DiagnosticKind::Semantic, "unsupported foreign declaration " + name->name + ": " + declaration.reason, expr.span);
    const auto found = locals_.find(name->name);
    if (found == locals_.end()) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unknown local: " + name->name, expr.span);
    }
    type = found->second.type;
    if (model_.types.is_scoped_handle(type))
      throw DiagnosticError(DiagnosticKind::Semantic, "Task and Executor handles cannot be aliased, escaped or used as ordinary values", expr.span);
    symbol = found->second.id;
    if (const auto narrow = narrowed_.find(*symbol); narrow != narrowed_.end()) {
      model_.narrowed_reads.emplace(id, type);
      type = narrow->second;
    }
  } else if (const auto* member = std::get_if<AstMemberExpr>(&expr.kind)) {
    const auto owner = expression(member->object);
    if (model_.types.get(owner).resource && !unsafe_depth_)
      throw DiagnosticError(DiagnosticKind::Semantic, "resource representation fields require unsafe; use its safe methods", expr.span);
    const auto found = struct_types_.find(owner);
    if (found == struct_types_.end())
      throw DiagnosticError(DiagnosticKind::Semantic, "member access requires a struct value", expr.span);
    const auto& fields = model_.structures[found->second.value].fields;
    std::optional<std::uint32_t> index;
    for (std::size_t i = 0; i < fields.size(); ++i)
      if (fields[i].name == member->name) index = static_cast<std::uint32_t>(i);
    if (!index)
      throw DiagnosticError(DiagnosticKind::Semantic, "unknown field or method requires a call: " + member->name, expr.span);
    type = fields[*index].type;
    model_.expressions.emplace(id, ExpressionInfo{type, {}, {}, {}, {}, index});
  } else if (const auto *negated = std::get_if<AstNotExpr>(&expr.kind)) {
    expression(negated->operand, model_.types.boolean());
    type = model_.types.boolean();
  } else if (const auto *binary = std::get_if<AstBinaryExpr>(&expr.kind);
             binary && (binary->op == BinaryOp::And || binary->op == BinaryOp::Or)) {
    expression(binary->lhs, model_.types.boolean());
    const auto saved_narrowing = narrowed_;
    refine_condition(binary->lhs, binary->op == BinaryOp::And);
    expression(binary->rhs, model_.types.boolean());
    narrowed_ = saved_narrowing;
    type = model_.types.boolean();
  } else if (const auto *binary = std::get_if<AstBinaryExpr>(&expr.kind)) {
    if (binary->op == BinaryOp::ShiftLeft || binary->op == BinaryOp::ShiftRight) {
      type = known_type(binary->lhs).value_or(expected.value_or(model_.types.i64()));
      const auto count_type = known_type(binary->rhs).value_or(model_.types.i64());
      if (!model_.types.is_integer(type) || !model_.types.is_integer(count_type))
        throw DiagnosticError(DiagnosticKind::Semantic, "shift requires integer operands", expr.span);
      expression(binary->lhs, type);
      expression(binary->rhs, count_type);
      const auto count = constant_integer(binary->rhs);
      const auto width = model_.types.integer_width(type);
      if (count && (taipan_integer_negative(count->bits, model_.types.integer_width(count->type), model_.types.integer_signed(count->type)) || count->bits >= width))
        throw DiagnosticError(DiagnosticKind::Semantic, "shift count must be nonnegative and less than the type bit width", ast_.expr(binary->rhs).span);
      check_runtime_symbols(expr.span);
      if (expected) require_type(type, *expected, expr.span);
      model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
      return type;
    }
    auto operand_type = known_type(binary->lhs);
    if (!operand_type) operand_type = known_type(binary->rhs);
    const auto rhs_type = known_type(binary->rhs);
    if ((binary->op == BinaryOp::Multiply || binary->op == BinaryOp::Add)
        && (rhs_type == model_.types.string() || rhs_type == model_.types.string_literal())) operand_type = model_.types.string();
    if (operand_type == model_.types.string_literal()) operand_type = model_.types.string();
    if (operand_type == model_.types.string()) {
      if (binary->op == BinaryOp::Add || binary->op == BinaryOp::Multiply) {
        const auto lhs = known_type(binary->lhs);
        const bool reversed = binary->op == BinaryOp::Multiply && lhs != model_.types.string() && lhs != model_.types.string_literal();
        expression(binary->lhs, reversed ? model_.types.i64() : model_.types.string());
        expression(binary->rhs, binary->op == BinaryOp::Multiply && !reversed ? model_.types.i64() : model_.types.string());
        type = model_.types.string();
        check_runtime_symbols(expr.span);
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}, binary->op == BinaryOp::Add ? BuiltinId::StringConcat : BuiltinId::StringRepeat});
        if (expected) require_type(type, *expected, expr.span);
        return type;
      }
      if (!is_comparison(binary->op))
        throw DiagnosticError(DiagnosticKind::Semantic, "invalid binary operand type", expr.span);
    }
    if (!operand_type && binary->op == BinaryOp::Divide)
      operand_type = literal_context(id) == model_.types.f64() && expected && model_.types.is_float(*expected)
          ? *expected : literal_context(id);
    const bool comparison = is_comparison(binary->op);
    if (!operand_type && !comparison)
      operand_type = expected;
    if (!operand_type && comparison)
      operand_type = literal_context(id);
    if (!operand_type) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "operands require a concrete type context",
                            expr.span);
    }
    if (!model_.types.is_numeric(*operand_type) && *operand_type != model_.types.string() &&
        !(comparison && *operand_type == model_.types.character()) &&
        !((binary->op == BinaryOp::Equal || binary->op == BinaryOp::NotEqual) &&
          *operand_type == model_.types.boolean())) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "invalid binary operand type", expr.span);
    }
    const bool integer_only = binary->op == BinaryOp::FloorDivide || binary->op == BinaryOp::Modulo
        || binary->op == BinaryOp::BitAnd || binary->op == BinaryOp::BitOr || binary->op == BinaryOp::BitXor;
    if (integer_only && !model_.types.is_integer(*operand_type))
      throw DiagnosticError(DiagnosticKind::Semantic, "operator requires integer operands", expr.span);
    expression(binary->lhs, operand_type);
    expression(binary->rhs, operand_type);
    type = comparison ? model_.types.boolean() : *operand_type;
    if (model_.types.is_integer(*operand_type) && (binary->op == BinaryOp::Add || binary->op == BinaryOp::Subtract || binary->op == BinaryOp::Multiply))
      check_runtime_symbols(expr.span);
    if ((binary->op == BinaryOp::Divide || binary->op == BinaryOp::FloorDivide || binary->op == BinaryOp::Modulo)
        && model_.types.is_integer(*operand_type)) {
      const auto rhs = constant_integer(binary->rhs);
      if (rhs && rhs->bits == 0)
        throw DiagnosticError(DiagnosticKind::Semantic, "integer division or modulo by zero", ast_.expr(binary->rhs).span);
      if (binary->op == BinaryOp::Divide) type = model_.types.f64();
      check_runtime_symbols(expr.span);
    }
  } else {
    const auto &call = std::get<AstCallExpr>(expr.kind);
    if (const auto query = layout_query(call.callee)) {
      const auto& applied = std::get<AstTypeApplyExpr>(ast_.expr(call.callee).kind);
      if (applied.arguments.size() != 1 || !call.arguments.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, "core.mem layout query takes one type and no values", expr.span);
      const auto subject = resolve_type(applied.arguments.front());
      if (!model_.types.has_plain_layout(subject))
        throw DiagnosticError(DiagnosticKind::Semantic, "core.mem layout requires plain data or a pointer", expr.span);
      const auto result = model_.types.usize();
      if (expected) require_type(result, *expected, expr.span);
      ExpressionInfo callee{model_.types.function_type({}, result), {}, {}, *query};
      callee.type_argument = subject;
      model_.expressions.emplace(call.callee, callee);
      model_.expressions.emplace(id, ExpressionInfo{result, {}, {}});
      return result;
    }
    if (const auto pointer = pointer_constructor(call.callee)) {
      const auto [builtin, result] = *pointer;
      const bool allocate = builtin == BuiltinId::AllocAllocate;
      if (!unsafe_depth_) throw DiagnosticError(DiagnosticKind::Semantic,
          allocate ? "alloc.allocate requires unsafe" : "core.ptr requires unsafe", expr.span);
      std::vector<TypeId> parameters;
      if (allocate) {
        if (call.arguments.size() > 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
          throw DiagnosticError(DiagnosticKind::Semantic, "alloc.allocate[T]() accepts an optional element count", expr.span);
        if (!call.arguments.empty()) {
          const auto count = call.arguments.front();
          const auto length = known_type(count).value_or(literal_context(count));
          if (!model_.types.is_integer(length))
            throw DiagnosticError(DiagnosticKind::Semantic, "allocation count must be an integer", expr.span);
          expression(count, length);
          if (const auto n = constant_integer(count); n &&
              (taipan_integer_negative(n->bits, model_.types.integer_width(n->type), model_.types.integer_signed(n->type))
                || n->bits > INT64_MAX))
            throw DiagnosticError(DiagnosticKind::Semantic, "allocation count is out of range", expr.span);
          parameters.push_back(length);
        }
        check_runtime_symbols(expr.span);
      } else if (!call.arguments.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, "core.ptr.null[T]() takes no arguments", expr.span);
      if (expected) require_type(result, *expected, expr.span);
      model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type(parameters, result), {}, {}, builtin});
      model_.expressions.emplace(id, ExpressionInfo{result, {}, {}});
      return result;
    }
    if (const auto storage = storage_constructor(call.callee)) {
      std::vector<TypeId> parameters;
      auto builtin = model_.types.is_collection(*storage) ? BuiltinId::CollectionCreate : BuiltinId::VecCreate;
      if (model_.types.is_element_storage(*storage)) {
        if (call.arguments.size() > 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
          throw DiagnosticError(DiagnosticKind::Semantic, "Storage[T]() takes an optional positional capacity", expr.span);
        if (!call.arguments.empty()) {
          parameters.push_back(model_.types.i64());
          expression(call.arguments.front(), parameters.front());
        }
      } else if (model_.types.is_box(*storage) || model_.types.is_lock(*storage)) {
        const bool box = model_.types.is_box(*storage);
        if (call.arguments.size() != 1 || (!call.argument_names.empty() && !call.argument_names.front().empty()))
          throw DiagnosticError(DiagnosticKind::Semantic, box ? "Box[T](value) requires one positional argument"
              : "lock constructor requires one positional argument", expr.span);
        builtin = box ? BuiltinId::BoxCreate : BuiltinId::SyncCreate;
        parameters.push_back(model_.types.get(*storage).parameters.front());
        expression(call.arguments.front(), parameters.front());
      } else if (!call.arguments.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, model_.types.is_collection(*storage) ? "collection constructor takes no arguments" : "Vec[T]() takes no arguments", expr.span);
      check_runtime_symbols(expr.span);
      if (expected) require_type(*storage, *expected, expr.span);
      model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type(parameters, *storage), {}, {}, builtin});
      model_.expressions.emplace(id, ExpressionInfo{*storage, {}, {}});
      return *storage;
    }
    if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(call.callee).kind)) {
      const auto owner = known_type(member->object);
      if (owner && model_.types.get(*owner).kind == TypeKind::Task) {
        if (member->name != "join")
          throw DiagnosticError(DiagnosticKind::Semantic, "unknown Task method: " + member->name, expr.span);
        if (!call.arguments.empty())
          throw DiagnosticError(DiagnosticKind::Semantic, "Task.join() takes no arguments", expr.span);
        handle_read(member->object, *owner, "Task.join() requires a local Task binding");
        type = *model_.types.get(*owner).result;
        if (expected) require_type(type, *expected, expr.span);
        model_.task_joins.emplace(id, member->object);
        model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type({*owner}, type), {}, {}, {}, {}, {}, true});
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        return type;
      }
      if (owner && model_.types.is_lock(*owner))
        throw DiagnosticError(DiagnosticKind::Semantic, "use lock operations only in a with block", expr.span);
      if (owner && model_.types.is_storage(*owner)) {
        std::optional<BuiltinId> builtin;
        std::optional<AstFunctionId> vector_id;
        std::vector<TypeId> parameters{*owner};
        const bool vec = model_.types.is_vec(*owner);
        if (model_.types.is_box(*owner))
          throw DiagnosticError(DiagnosticKind::Semantic, "unknown Box method: " + member->name
              + "; use *box to read or *box = value to write", expr.span);
        if (model_.types.is_collection(*owner)) {
          const auto& shape = model_.types.get(*owner);
          parameters.push_back(shape.parameters.front());
          type = model_.types.boolean();
          if (member->name == "contains") builtin = BuiltinId::CollectionContains;
          else if (member->name == "remove") builtin = BuiltinId::CollectionRemove;
          else if (shape.kind == TypeKind::Set && member->name == "add") {
            builtin = BuiltinId::SetAdd;
            type = model_.types.void_type();
          } else if (shape.kind == TypeKind::HashMap && member->name == "get") {
            builtin = BuiltinId::MapGet;
            type = model_.types.optional_type(shape.parameters.back());
          } else throw DiagnosticError(DiagnosticKind::Semantic, "unknown collection method: " + member->name, expr.span);
        } else if (model_.types.is_element_storage(*owner)) {
          const auto element = model_.types.get(*owner).parameters.front();
          type = model_.types.void_type();
          if (member->name == "capacity") {
            builtin = BuiltinId::StorageCapacity;
            type = model_.types.i64();
          } else if (member->name == "reallocate") {
            builtin = BuiltinId::StorageReallocate;
            parameters.push_back(model_.types.i64());
          } else if (member->name == "initialize") {
            builtin = BuiltinId::StorageInitialize;
            parameters.push_back(element);
          } else if (member->name == "take") {
            builtin = BuiltinId::VecPop;
            type = element;
          } else if (member->name == "release") builtin = BuiltinId::StorageRelease;
          else throw DiagnosticError(DiagnosticKind::Semantic, "unknown Storage method: " + member->name, expr.span);
        } else if (vec) {
          const auto signature = vector_method(*owner, member->name, expr.span);
          vector_id = signature.id;
          parameters = signature.parameters;
          type = signature.return_type;
        } else if (member->name == "read") {
          builtin = BuiltinId::BufferRead; parameters.push_back(model_.types.i64()); type = model_.types.u32();
        } else if (member->name == "write") {
          builtin = BuiltinId::BufferWrite; parameters.push_back(model_.types.i64()); parameters.push_back(model_.types.u32()); type = model_.types.void_type();
        } else if (member->name == "length") {
          builtin = BuiltinId::BufferLength; type = model_.types.i64();
        } else throw DiagnosticError(DiagnosticKind::Semantic, "unknown Buffer method: " + member->name, expr.span);
        const std::string storage = model_.types.is_collection(*owner) ? "collection" : model_.types.is_element_storage(*owner) ? "Storage" : vec ? "Vec" : "Buffer";
        if (call.arguments.size() + 1 != parameters.size())
          throw DiagnosticError(DiagnosticKind::Semantic, "incorrect " + storage + " method argument count", expr.span);
        for (const auto& name : call.argument_names)
          if (!name.empty()) throw DiagnosticError(DiagnosticKind::Semantic, storage + " methods require positional arguments", expr.span);
        check_runtime_symbols(expr.span);
        expression(member->object, parameters[0]);
        for (std::size_t i = 0; i < call.arguments.size(); ++i) expression(call.arguments[i], parameters[i + 1]);
        if (builtin == BuiltinId::BufferWrite)
          if (std::holds_alternative<AstIntegerExpr>(ast_.expr(call.arguments[1]).kind) && model_.integer_literals.at(call.arguments[1]) > 255)
            throw DiagnosticError(DiagnosticKind::Semantic, "Buffer byte value must be between 0 and 255", ast_.expr(call.arguments[1]).span);
        model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type(parameters, type), {}, {}, builtin, {}, {}, true, {}, vector_id});
        if (expected) require_type(type, *expected, expr.span);
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        return type;
      }
      if (owner == model_.types.string() || owner == model_.types.string_literal()) {
        const auto method = string_method(member->name, model_.types);
        if (member->name == "removeprefix" || member->name == "removesuffix")
          throw DiagnosticError(DiagnosticKind::Semantic, "unknown str method: " + member->name
              + "; use " + (member->name == "removeprefix" ? "startswith" : "endswith")
              + " and slicing for a single boundary match, or remove for all matches", expr.span);
        if (!method) throw DiagnosticError(DiagnosticKind::Semantic, "unknown str method: " + member->name, expr.span);
        const auto builtin = method->builtin;
        type = method->result;
        std::vector<TypeId> parameters{model_.types.string()};
        const auto count = call.arguments.size();
        switch (builtin) {
        case BuiltinId::StringIsAlpha:
        case BuiltinId::StringIsAlnum:
        case BuiltinId::StringIsAscii:
        case BuiltinId::StringIsDecimal:
        case BuiltinId::StringIsDigit:
        case BuiltinId::StringIsNumeric:
        case BuiltinId::StringIsSpace:
        case BuiltinId::StringIsLower:
        case BuiltinId::StringIsUpper:
        case BuiltinId::StringIsTitle:
        case BuiltinId::StringIsPrintable:
        case BuiltinId::StringCasefold:
        case BuiltinId::StringUpper:
        case BuiltinId::StringLower:
          if (count) throw DiagnosticError(DiagnosticKind::Semantic, member->name + " takes no arguments", expr.span);
          break;
        case BuiltinId::StringStrip:
        case BuiltinId::StringLStrip:
        case BuiltinId::StringRStrip:
          if (count > 1) throw DiagnosticError(DiagnosticKind::Semantic, member->name + " takes zero or one argument", expr.span);
          if (count) parameters.push_back(model_.types.string());
          break;
        case BuiltinId::StringSplit:
        case BuiltinId::StringRSplit: {
          if (count > 2) throw DiagnosticError(DiagnosticKind::Semantic, member->name + " takes up to two arguments", expr.span);
          bool named = false, separator = false, limit = false;
          for (std::size_t i = 0; i < count; ++i) {
            const auto& name = call.argument_names.at(i);
            if (named && name.empty())
              throw DiagnosticError(DiagnosticKind::Semantic, "positional argument follows named argument", expr.span);
            named |= !name.empty();
            const auto& arg = ast_.expr(call.arguments[i]);
            if (!separator && (name == "sep" || (name.empty() && i == 0))) {
              if (const auto* text = std::get_if<AstStringExpr>(&arg.kind); text && text->value.empty())
                throw DiagnosticError(DiagnosticKind::Semantic, "empty separator", arg.span);
              parameters.push_back(known_type(call.arguments[i]) == model_.types.none() ? model_.types.none() : model_.types.string());
              separator = true;
            } else if (!limit && (name == "maxsplit" || (name.empty() && i == 1))) {
              parameters.push_back(model_.types.i64());
              limit = true;
            } else throw DiagnosticError(DiagnosticKind::Semantic, "unknown or repeated " + member->name + " argument: " + name, arg.span);
          }
          break;
        }
        case BuiltinId::StringSplitLines:
          if (count > 1) throw DiagnosticError(DiagnosticKind::Semantic, "splitlines takes zero or one argument", expr.span);
          if (count) parameters.push_back(model_.types.boolean());
          break;
        case BuiltinId::StringJoin:
          if (count != 1) throw DiagnosticError(DiagnosticKind::Semantic, "join takes one argument", expr.span);
          if (known_type(call.arguments[0]) == model_.types.slice_type(model_.types.string()))
            parameters.push_back(model_.types.slice_type(model_.types.string()));
          else parameters.push_back(model_.types.vec_type(model_.types.string()));
          break;
        case BuiltinId::StringRFind:
        case BuiltinId::StringFind:
        case BuiltinId::StringCount:
        case BuiltinId::StringStartsWith:
        case BuiltinId::StringEndsWith:
          if (count < 1 || count > 3) throw DiagnosticError(DiagnosticKind::Semantic, member->name + " takes one to three arguments", expr.span);
          parameters.push_back(model_.types.string());
          for (std::size_t i = 1; i < count; ++i) parameters.push_back(model_.types.i64());
          break;
        case BuiltinId::StringReplace:
          if (member->name == "remove") {
            if (count != 1) throw DiagnosticError(DiagnosticKind::Semantic, "remove takes one argument", expr.span);
            parameters.push_back(model_.types.string());
            break;
          }
          if (count < 2 || count > 3) throw DiagnosticError(DiagnosticKind::Semantic, "replace takes two or three arguments", expr.span);
          parameters.insert(parameters.end(), {model_.types.string(), model_.types.string()});
          if (count == 3) parameters.push_back(model_.types.i64());
          break;
        default: throw DiagnosticError(DiagnosticKind::Internal, "invalid str method", expr.span);
        }
        for (const auto& name : call.argument_names)
          if (!name.empty() && builtin != BuiltinId::StringSplit && builtin != BuiltinId::StringRSplit
              && !(builtin == BuiltinId::StringSplitLines && name == "keepends"))
            throw DiagnosticError(DiagnosticKind::Semantic, "str methods require positional arguments", expr.span);
        expression(member->object, parameters.front());
        for (std::size_t i = 0; i < count; ++i) expression(call.arguments[i], parameters[i + 1]);
        check_runtime_symbols(expr.span);
        model_.expressions.emplace(call.callee, ExpressionInfo{model_.types.function_type(parameters, type), {}, {}, builtin, {}, {}, true});
        if (expected) require_type(type, *expected, expr.span);
        model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
        return type;
      }
      const auto* function = member_function(*member);
      if (!function)
        throw DiagnosticError(DiagnosticKind::Semantic, "unknown struct method/function: " + member->name, ast_.expr(call.callee).span);
      bool type_access = false;
      if (const auto* owner = std::get_if<AstNameExpr>(&ast_.expr(member->object).kind))
        type_access = !locals_.contains(owner->name) && struct_names_.contains(owner->name);
      if (type_access == function->receiver)
        throw DiagnosticError(DiagnosticKind::Semantic, "instance methods require a value; associated functions require the struct name", expr.span);
      const std::size_t offset = function->receiver ? 1 : 0;
      if (call.arguments.size() + offset != function->parameters.size())
        throw DiagnosticError(DiagnosticKind::Semantic, "incorrect argument count for " + member->name, expr.span);
      for (const auto& name : call.argument_names)
        if (!name.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "named arguments currently require a struct constructor", expr.span);
      if (function->receiver) expression(member->object, function->parameters[0]);
      for (std::size_t i = 0; i < call.arguments.size(); ++i)
        expression(call.arguments[i], function->parameters[i + offset]);
      type = function->return_type;
      model_.expressions.emplace(call.callee, ExpressionInfo{function->type, {}, function->id, {}, {}, {}, function->receiver});
      if (expected) require_type(type, *expected, expr.span);
      model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
      return type;
    }
    const auto *name = std::get_if<AstNameExpr>(&ast_.expr(call.callee).kind);
    if (!name || locals_.contains(name->name)) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "expected direct function call",
                            ast_.expr(call.callee).span);
    }
    if (const auto found = struct_names_.find(name->name); found != struct_names_.end()) {
      const auto& structure = model_.structures[found->second.value];
      if (model_.types.get(structure.type).resource && !unsafe_depth_)
        throw DiagnosticError(DiagnosticKind::Semantic, "adopting an external resource requires unsafe", expr.span);
      if (call.arguments.size() != structure.fields.size())
        throw DiagnosticError(DiagnosticKind::Semantic, "constructor requires every field exactly once: " + name->name, expr.span);
      std::vector<std::uint32_t> indices;
      std::vector<bool> seen(structure.fields.size());
      bool named = false;
      for (std::size_t i = 0; i < call.arguments.size(); ++i) {
        const auto argument_name = call.argument_names.empty() ? std::string{} : call.argument_names.at(i);
        auto index = i;
        if (!argument_name.empty()) {
          named = true;
          index = structure.fields.size();
          for (std::size_t j = 0; j < structure.fields.size(); ++j)
            if (structure.fields[j].name == argument_name) index = j;
          if (index == structure.fields.size())
            throw DiagnosticError(DiagnosticKind::Semantic, "unknown constructor field: " + argument_name, ast_.expr(call.arguments[i]).span);
        } else if (named) {
          throw DiagnosticError(DiagnosticKind::Semantic, "positional argument follows named argument", ast_.expr(call.arguments[i]).span);
        }
        if (seen[index])
          throw DiagnosticError(DiagnosticKind::Semantic, "duplicate constructor field: " + structure.fields[index].name, ast_.expr(call.arguments[i]).span);
        seen[index] = true;
        expression(call.arguments[i], structure.fields[index].type);
        indices.push_back(static_cast<std::uint32_t>(index));
      }
      type = structure.type;
      model_.constructors.emplace(id, ConstructInfo{structure.id, std::move(indices)});
      model_.expressions.emplace(call.callee, ExpressionInfo{
          model_.types.function_type(model_.types.get(type).parameters, type), {}, {}, {}, structure.id});
      if (expected) require_type(type, *expected, expr.span);
      model_.expressions.emplace(id, ExpressionInfo{type, {}, {}});
      return type;
    }
    if (proto_names_.contains(name->name))
      throw DiagnosticError(DiagnosticKind::Semantic, "proto cannot be instantiated: " + name->name, expr.span);
    const auto found = functions_.find(name->name);
    if (found == functions_.end() && concurrent::is_constructor(name->name))
      return task_expression(id, name->name, expected);
    if (found == functions_.end() && (name->name == concurrent::task.name || name->name == concurrent::executor.name))
      throw DiagnosticError(DiagnosticKind::Semantic, "unknown function: " + name->name + " (import it from std.concurrent)", ast_.expr(call.callee).span);
    if (found == functions_.end() && name->name == time::sleep_ms.name())
      throw DiagnosticError(DiagnosticKind::Semantic, "unknown function: sleep_ms (import it from std.time)", ast_.expr(call.callee).span);
    const auto builtin = find_builtin(name->name);
    for (std::size_t i = 0; i < call.argument_names.size(); ++i)
      if (!call.argument_names[i].empty()
          && !(found == functions_.end() && builtin == BuiltinId::MathIsclose && i >= 2)
          && !(found == functions_.end() && i == 1
              && ((builtin == BuiltinId::Sum && call.argument_names[i] == "start")
                  || (builtin == BuiltinId::IntConvert && call.argument_names[i] == "base"))))
        throw DiagnosticError(DiagnosticKind::Semantic, "named arguments currently require a struct constructor, sum start, int base or isclose tolerance", expr.span);
    if (found != functions_.end()) for (std::size_t i = 0; i < model_.types.size(); ++i)
      if (model_.types.get(TypeId{static_cast<std::uint32_t>(i)}).releaser == found->second.id)
        throw DiagnosticError(DiagnosticKind::Semantic, "resource release function is reserved for automatic cleanup", expr.span);
    for (const auto& unsupported : ast_.foreign_unsupported) if (unsupported.name == name->name)
      throw DiagnosticError(DiagnosticKind::Semantic, "unsupported foreign declaration " + name->name + ": " + unsupported.reason, ast_.expr(call.callee).span);
    if (found == functions_.end() && builtin) {
      return builtin_expression(id, *builtin, name->name, expected);
    } else if (found == functions_.end()) {
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unknown function: " + name->name,
                            ast_.expr(call.callee).span);
    } else {
      const auto &function = found->second;
      const auto& foreign = ast_.function(function.id).foreign;
      if (foreign && !unsafe_depth_)
        throw DiagnosticError(DiagnosticKind::Semantic, "FFI call requires unsafe", expr.span);
      if (!unsafe_depth_ && (model_.types.get(function.return_type).kind == TypeKind::Pointer ||
          std::any_of(function.parameters.begin(), function.parameters.end(), [&](TypeId type) { return model_.types.get(type).kind == TypeKind::Pointer; })))
        throw DiagnosticError(DiagnosticKind::Semantic, "pointer call requires unsafe", expr.span);
      if (call.arguments.size() != function.parameters.size()) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "incorrect argument count for " + name->name,
                              expr.span);
      }
      for (std::size_t i = 0; i < call.arguments.size(); ++i) {
        const auto argument = call.arguments[i];
        if (foreign && foreign->bridge && foreign->c_strings.at(i)
            && std::holds_alternative<AstStringExpr>(ast_.expr(argument).kind)) {
          model_.expressions.emplace(argument, ExpressionInfo{function.parameters[i], {}, {}});
        } else if (foreign && foreign->bridge && foreign->c_strings.at(i) && known_type(argument) == model_.types.string()) {
          check_runtime_symbols(expr.span);
          expression(argument, model_.types.string());
        } else expression(argument, function.parameters[i]);
      }
      type = function.return_type;
      if (std::any_of(function.parameters.begin(), function.parameters.end(), [&](TypeId type) { return model_.types.get(type).kind == TypeKind::Pointer; })) {
        narrowed_.clear(); constant_initializers_.clear();
      }
      model_.expressions.emplace(
          call.callee, ExpressionInfo{function.type, {}, function.id});
    }
  }
  if (expected)
    require_type(type, *expected, expr.span);
  model_.expressions.emplace(id, ExpressionInfo{type, symbol, {}});
  if (model_.types.is_integer(type)) validate_integer_constant(id);
  return type;
}

TypeId Semantic::range(AstExprId id) {
  const auto& expr = ast_.expr(id);
  const auto* call = std::get_if<AstCallExpr>(&expr.kind);
  const auto* name = call ? std::get_if<AstNameExpr>(&ast_.expr(call->callee).kind) : nullptr;
  if (!name || name->name != "range" || locals_.contains(name->name) || functions_.contains(name->name))
    throw DiagnosticError(DiagnosticKind::Semantic, "for requires the builtin range iterable", expr.span);
  if (call->arguments.empty() || call->arguments.size() > 3)
    throw DiagnosticError(DiagnosticKind::Semantic, "range requires one to three arguments", expr.span);
  for (const auto& name : call->argument_names)
    if (!name.empty()) throw DiagnosticError(DiagnosticKind::Semantic, "named arguments currently require a struct constructor", expr.span);
  auto element = model_.types.i64();
  for (const auto argument : call->arguments) {
    if (const auto known = known_type(argument)) { element = *known; break; }
  }
  if (!model_.types.is_integer(element))
    throw DiagnosticError(DiagnosticKind::Semantic, "range requires integer arguments", expr.span);
  for (const auto argument : call->arguments) expression(argument, element);
  bool check_step = call->arguments.size() == 3;
  if (check_step) {
    const auto step = constant_integer(call->arguments[2]);
    if (step && step->bits == 0)
      throw DiagnosticError(DiagnosticKind::Semantic, "range step must not be zero", ast_.expr(call->arguments[2]).span);
    check_step = !step.has_value();
    if (check_step) check_runtime_symbols(expr.span);
  }
  const auto type = model_.types.range_type(element);
  model_.expressions.emplace(call->callee, ExpressionInfo{
      model_.types.function_type(std::vector<TypeId>(call->arguments.size(), element), type), {}, {}, BuiltinId::Range});
  model_.expressions.emplace(id, ExpressionInfo{type, {}, {}, BuiltinId::Range});
  model_.ranges.emplace(id, RangeInfo{element, call->arguments, check_step});
  return element;
}

unsigned Semantic::statements(const std::vector<AstStmtId> &body,
                          TypeId return_type) {
  constexpr unsigned fallthrough = 1, returned = 2, broken = 4, continued = 8;
  unsigned flow = fallthrough;
  for (const auto id : body) {
    const auto &stmt = ast_.stmt(id);
    if (!(flow & fallthrough))
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "unreachable statement after control transfer", stmt.span);
    unsigned next = fallthrough;
    if (const auto* guard = std::get_if<AstWithStmt>(&stmt.kind)) {
      const auto& context = ast_.expr(guard->context);
      const auto* call = std::get_if<AstCallExpr>(&context.kind);
      const auto* member = call ? std::get_if<AstMemberExpr>(&ast_.expr(call->callee).kind) : nullptr;
      if (!member || !call->arguments.empty())
        throw DiagnosticError(DiagnosticKind::Semantic, "with requires lock(), read() or write() without arguments", context.span);
      const auto owner = expression(member->object, known_type(member->object));
      if (!model_.types.is_lock(owner))
        throw DiagnosticError(DiagnosticKind::Semantic, "with requires a Mutex or RwLock", context.span);
      const auto& lock = model_.types.get(owner);
      const bool read = member->name == "read";
      if (lock.kind == TypeKind::Mutex ? member->name != "lock" : !read && member->name != "write")
        throw DiagnosticError(DiagnosticKind::Semantic, "use lock() for Mutex or read()/write() for RwLock", context.span);
      const auto element = lock.parameters.front();
      check_runtime_symbols(context.span);
      check_import_alias(guard->name, stmt.span);
      if (locals_.contains(guard->name))
        throw DiagnosticError(DiagnosticKind::Semantic, "duplicate local: " + guard->name, stmt.span);
      const auto builtin = read ? BuiltinId::SyncRead : BuiltinId::SyncWrite;
      model_.expressions.emplace(call->callee, ExpressionInfo{model_.types.function_type({owner}, element), {}, {}, builtin, {}, {}, true});
      model_.expressions.emplace(guard->context, ExpressionInfo{element, {}, {}});
      const auto outer = locals_;
      const SymbolId symbol{next_symbol_++};
      locals_.emplace(guard->name, LocalSymbol{symbol, element});
      model_.variables.emplace(id, VariableInfo{symbol, element});
      if (read) read_guards_.insert(symbol);
      next = statements(guard->body, return_type);
      locals_ = outer;
      narrowed_.clear();
    } else if (const auto* region = std::get_if<AstUnsafeStmt>(&stmt.kind)) {
      const auto outer = locals_;
      ++unsafe_depth_;
      next = statements(region->body, return_type);
      --unsafe_depth_;
      locals_ = outer;
      narrowed_.clear();
    } else if (const auto* store = std::get_if<AstPointerAssignStmt>(&stmt.kind)) {
      const auto pointer_type = expression(store->pointer, known_type(store->pointer));
      const bool raw = model_.types.get(pointer_type).kind == TypeKind::Pointer;
      if (!raw && !model_.types.is_box(pointer_type))
        throw DiagnosticError(DiagnosticKind::Semantic, "pointer store requires a pointer or Box", stmt.span);
      if (raw && !unsafe_depth_)
        throw DiagnosticError(DiagnosticKind::Semantic, "pointer store requires unsafe", stmt.span);
      expression(store->value, model_.types.get(pointer_type).parameters.front());
      if (raw) {
        // A raw write can invalidate a previous proof about an addressed value.
        narrowed_.clear();
        constant_initializers_.clear();
      }
    } else if (const auto *variable = std::get_if<AstVariableStmt>(&stmt.kind)) {
      check_import_alias(variable->name, stmt.span);
      if (locals_.contains(variable->name)) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "duplicate local: " + variable->name, stmt.span);
      }
      const bool inferred = variable->type.name == "auto";
      auto context = inferred
          ? known_type(variable->initializer).value_or(literal_context(variable->initializer))
          : resolve_type(variable->type);
      if (inferred && context == model_.types.string_literal()) context = model_.types.string();
      const auto previous_creation = scoped_creation_;
      if (inferred) scoped_creation_ = variable->initializer;
      const auto type = inferred ? expression(variable->initializer, context) : context;
      scoped_creation_ = previous_creation;
      if (variable->capture) check_lambda_capture(type, stmt.span);
      if (type == model_.types.void_type())
        throw DiagnosticError(DiagnosticKind::Semantic,
                              inferred ? "auto initializer must produce a value"
                                       : "None is only allowed as a return type",
                              variable->type.span);
      if (!inferred) expression(variable->initializer, type);
      const SymbolId symbol{next_symbol_++};
      locals_.emplace(variable->name, LocalSymbol{symbol, type});
      model_.variables.emplace(id, VariableInfo{symbol, type});
      if (!assigned_names_.contains(variable->name))
        constant_initializers_.emplace(symbol, variable->initializer);
    } else if (const auto *assign = std::get_if<AstAssignStmt>(&stmt.kind)) {
      const auto found = locals_.find(assign->name);
      if (found == locals_.end())
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "unknown assignment target: " + assign->name,
                              stmt.span);
      const auto local = found->second;
      check_guard_rebind(local.id, stmt.span);
      if (model_.types.is_scoped_handle(local.type))
        throw DiagnosticError(DiagnosticKind::Semantic, "Task and Executor handles cannot be reassigned", stmt.span);
      if (receiver_ == local.id && model_.types.get(local.type).resource)
        throw DiagnosticError(DiagnosticKind::Semantic, "resource receiver replacement requires an ownership transfer contract", stmt.span);
      expression(assign->value, local.type);
      narrowed_.erase(local.id);
      model_.assignments.emplace(id, VariableInfo{local.id, local.type});
    } else if (const auto* assign = std::get_if<AstFieldAssignStmt>(&stmt.kind)) {
      if (const auto* index = std::get_if<AstIndexExpr>(&ast_.expr(assign->target).kind)) {
        const auto owner = known_type(index->object);
        if (owner && struct_types_.contains(*owner)) {
          if (!follows(*owner, "MutableIndexable"))
            throw DiagnosticError(DiagnosticKind::Semantic, "indexed assignment requires @follows(MutableIndexable[T])", stmt.span);
          const auto call = generics_->sequence_call(assign->target, index->object, "set", {index->index, assign->value}, id);
          (void)expression(call);
          continue;
        }
      }
      const auto known = known_type(assign->target);
      if (known) expression(assign->value, known);
      const auto type = expression(assign->target);
      const auto place = field_place(assign->target);
      if (place && read_guards_.contains(place->root))
        throw DiagnosticError(DiagnosticKind::Semantic, "RwLock read binding is read-only", stmt.span);
      if (const auto* member = std::get_if<AstMemberExpr>(&ast_.expr(assign->target).kind);
          member && model_.types.get(model_.expressions.at(member->object).type).resource)
        throw DiagnosticError(DiagnosticKind::Semantic, "resource representation is fixed after adoption; rebind the whole resource", stmt.span);
      if (place) for (const auto& [name, local] : locals_) {
        (void)name;
        if (local.id == place->root && model_.types.get(local.type).resource)
          throw DiagnosticError(DiagnosticKind::Semantic, "resource representation is fixed after adoption; rebind the whole resource", stmt.span);
      }
      const auto* index = std::get_if<AstIndexExpr>(&ast_.expr(assign->target).kind);
      const bool vec = index && model_.types.is_vec(model_.expressions.at(index->object).type);
      if (!place && !vec && !(index && model_.types.is_collection(model_.expressions.at(index->object).type))) indexed_assignment(id, assign->target);
      if (!known) expression(assign->value, type);
      if (place) model_.field_assignments.emplace(id, *place);
    } else if (const auto *expr = std::get_if<AstExprStmt>(&stmt.kind)) {
      const auto previous_creation = scoped_creation_;
      const auto known = known_type(expr->value);
      if (known && model_.types.get(*known).kind == TypeKind::Task) scoped_creation_ = expr->value;
      (void)expression(expr->value);
      scoped_creation_ = previous_creation;
    } else if (const auto *branch = std::get_if<AstIfStmt>(&stmt.kind)) {
      expression(branch->condition, model_.types.boolean());
      const auto outer = locals_;
      const auto before = narrowed_;
      refine_condition(branch->condition, true);
      const auto yes_flow = statements(branch->yes, return_type);
      const auto yes_narrow = narrowed_;
      locals_ = outer;
      narrowed_ = before;
      refine_condition(branch->condition, false);
      const auto no_flow = statements(branch->no, return_type);
      const auto no_narrow = narrowed_;
      locals_ = outer;
      narrowed_.clear();
      if (!(yes_flow & fallthrough)) narrowed_ = no_narrow;
      else if (!(no_flow & fallthrough)) narrowed_ = yes_narrow;
      else for (const auto& [symbol, type] : yes_narrow)
        if (no_narrow.contains(symbol) && no_narrow.at(symbol) == type) narrowed_.emplace(symbol, type);
      next = yes_flow | no_flow;
    } else if (const auto* match = std::get_if<AstMatchStmt>(&stmt.kind)) {
      next = match_statement(id, *match, return_type);
    } else if (std::holds_alternative<AstWhileStmt>(stmt.kind) || std::holds_alternative<AstForStmt>(stmt.kind)) {
      const auto outer = locals_;
      // Facts about reassigned values cannot be carried around a back edge.
      for (const auto& [name, local] : locals_)
        if (assigned_names_.contains(name)) narrowed_.erase(local.id);
      const std::vector<AstStmtId>* loop_body;
      const std::vector<AstStmtId>* otherwise;
      if (const auto* loop = std::get_if<AstWhileStmt>(&stmt.kind)) {
        expression(loop->condition, model_.types.boolean());
        refine_condition(loop->condition, true);
        loop_body = &loop->body;
        otherwise = &loop->otherwise;
      } else {
        const auto& for_loop = std::get<AstForStmt>(stmt.kind);
        check_import_alias(for_loop.name, stmt.span);
        const auto iterable_type = known_type(for_loop.iterable);
        TypeId type;
        if (iterable_type && (model_.types.get(*iterable_type).kind == TypeKind::Array || model_.types.get(*iterable_type).kind == TypeKind::Slice || model_.types.is_vec(*iterable_type))) {
          expression(for_loop.iterable, iterable_type);
          model_.array_iterations.emplace(for_loop.iterable, *iterable_type);
          type = model_.types.get(*iterable_type).parameters.front();
        } else if (iterable_type && struct_types_.contains(*iterable_type)) {
          if (!follows(*iterable_type, "Iterable"))
            throw DiagnosticError(DiagnosticKind::Semantic, "iteration requires @follows(Iterable[T])", stmt.span);
          expression(for_loop.iterable, iterable_type);
          model_.array_iterations.emplace(for_loop.iterable, *iterable_type);
          type = sequence_method(*iterable_type, "get").return_type;
        } else type = range(for_loop.iterable);
        if (const auto found = locals_.find(for_loop.name); found != locals_.end()) {
          check_guard_rebind(found->second.id, stmt.span);
          require_type(type, found->second.type, stmt.span);
          model_.assignments.emplace(id, VariableInfo{found->second.id, type});
        } else {
          const SymbolId symbol{next_symbol_++};
          locals_.emplace(for_loop.name, LocalSymbol{symbol, type});
          model_.variables.emplace(id, VariableInfo{symbol, type});
        }
        loop_body = &for_loop.body;
        otherwise = &for_loop.otherwise;
      }
      ++loop_depth_;
      const auto body_flow = statements(*loop_body, return_type);
      --loop_depth_;
      locals_ = outer;
      narrowed_.clear();
      next = statements(*otherwise, return_type) | (body_flow & returned);
      if (body_flow & broken) next |= fallthrough;
      locals_ = outer;
      narrowed_.clear();
    } else if (std::holds_alternative<AstBreakStmt>(stmt.kind) || std::holds_alternative<AstContinueStmt>(stmt.kind)) {
      if (!loop_depth_)
        throw DiagnosticError(DiagnosticKind::Semantic, "loop control requires an enclosing loop body", stmt.span);
      next = std::holds_alternative<AstBreakStmt>(stmt.kind) ? broken : continued;
    } else {
      const auto &return_stmt = std::get<AstReturnStmt>(stmt.kind);
      if (return_type == model_.types.void_type()) {
        if (return_stmt.value)
          throw DiagnosticError(DiagnosticKind::Semantic,
                                "None function cannot return a value", stmt.span);
      } else {
        if (!return_stmt.value)
          throw DiagnosticError(DiagnosticKind::Semantic,
                                "return requires a value", stmt.span);
        expression(*return_stmt.value, return_type);
      }
      next = returned;
    }
    flow = (flow & ~fallthrough) | next;
  }
  return flow;
}

SemanticModel Semantic::analyze(const BodyReplay& replay) {
  declarations();
  for (const auto& [name, subject] : ast_.comptime_layouts) {
    const auto type = resolve_type(subject);
    if (!model_.types.has_plain_layout(type))
      throw DiagnosticError(DiagnosticKind::Semantic, "core.mem layout requires plain data or a pointer: " + name, subject.span);
  }
  for (const auto& [name, subject] : ast_.comptime_values) {
    const auto type = resolve_type(subject);
    // Closed aggregates may own storage recursively. Foreign handles,
    // addresses and synchronization objects are not compile-time values.
    std::set<TypeId> visited;
    const auto closed = [&](auto&& self, TypeId id) -> bool {
      if (!visited.insert(id).second) return true;
      const auto& field = model_.types.get(id);
      if (field.resource || field.kind == TypeKind::Pointer || field.kind == TypeKind::Opaque
          || model_.types.is_lock(id) || model_.types.is_collection(id) || model_.types.is_scoped_handle(id))
        return false;
      for (const auto child : field.parameters) if (!self(self, child)) return false;
      return true;
    };
    if (!closed(closed, type))
      throw DiagnosticError(DiagnosticKind::Semantic, "comptime: cannot evaluate a managed resource: " + name, subject.span);
  }
  generic_bounds();
  for (const auto &function : ast_.functions()) {
    locals_.clear();
    narrowed_.clear();
    assigned_names_.clear();
    constant_initializers_.clear();
    std::function<void(AstExprId)> collect_written_root = [&](AstExprId id) {
      const auto& kind = ast_.expr(id).kind;
      if (const auto* name = std::get_if<AstNameExpr>(&kind)) assigned_names_.insert(name->name);
      else if (const auto* member = std::get_if<AstMemberExpr>(&kind)) collect_written_root(member->object);
      else if (const auto* index = std::get_if<AstIndexExpr>(&kind)) collect_written_root(index->object);
    };
    // Address-taken values may change through a pointer on a later loop
    // iteration. Their initializer cannot prove a check unnecessary anywhere
    // in the function, even before the first syntactic pointer write.
    std::function<void(AstExprId)> collect_addresses = [&](AstExprId id) {
      std::visit([&](const auto& node) {
        using Node = std::remove_cvref_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, AstAddressExpr>) collect_written_root(node.operand);
        if constexpr (requires { node.operand; }) collect_addresses(node.operand);
        if constexpr (requires { node.object; }) collect_addresses(node.object);
        if constexpr (requires { node.lhs; node.rhs; }) { collect_addresses(node.lhs); collect_addresses(node.rhs); }
        if constexpr (requires { node.callee; }) {
          collect_addresses(node.callee);
          for (const auto argument : node.arguments) collect_addresses(argument);
        }
        if constexpr (requires { node.elements; }) for (const auto element : node.elements) collect_addresses(element);
        if constexpr (std::is_same_v<Node, AstIndexExpr>) collect_addresses(node.index);
        if constexpr (std::is_same_v<Node, AstSliceExpr>)
          for (const auto bound : {node.start, node.stop, node.step}) if (bound) collect_addresses(*bound);
      }, ast_.expr(id).kind);
    };
    std::function<void(const std::vector<AstStmtId>&)> collect_assignments = [&](const auto& body) {
      for (const auto id : body) {
        const auto& kind = ast_.stmt(id).kind;
        if (const auto* variable = std::get_if<AstVariableStmt>(&kind)) collect_addresses(variable->initializer);
        else if (const auto* assign = std::get_if<AstAssignStmt>(&kind)) {
          assigned_names_.insert(assign->name); collect_addresses(assign->value);
        } else if (const auto* assign = std::get_if<AstFieldAssignStmt>(&kind)) {
          collect_written_root(assign->target); collect_addresses(assign->target); collect_addresses(assign->value);
        } else if (const auto* store = std::get_if<AstPointerAssignStmt>(&kind)) {
          collect_addresses(store->pointer); collect_addresses(store->value);
        } else if (const auto* expression = std::get_if<AstExprStmt>(&kind)) collect_addresses(expression->value);
        else if (const auto* returned = std::get_if<AstReturnStmt>(&kind)) {
          if (returned->value) collect_addresses(*returned->value);
        } else if (const auto* branch = std::get_if<AstIfStmt>(&kind)) {
          collect_addresses(branch->condition); collect_assignments(branch->yes); collect_assignments(branch->no);
        } else if (const auto* loop = std::get_if<AstWhileStmt>(&kind)) {
          collect_addresses(loop->condition); collect_assignments(loop->body); collect_assignments(loop->otherwise);
        } else if (const auto* loop = std::get_if<AstForStmt>(&kind)) {
          assigned_names_.insert(loop->name); collect_addresses(loop->iterable);
          collect_assignments(loop->body); collect_assignments(loop->otherwise);
        } else if (const auto* match = std::get_if<AstMatchStmt>(&kind)) {
          collect_addresses(match->value);
          for (const auto& arm : match->arms) collect_assignments(arm.body);
        } else if (const auto* guard = std::get_if<AstWithStmt>(&kind)) {
          collect_addresses(guard->context);
          collect_assignments(guard->body);
        } else if (const auto* region = std::get_if<AstUnsafeStmt>(&kind)) collect_assignments(region->body);
      }
    };
    self_type_ = function.owner ? std::optional{model_.structures[function.owner->value].type} : std::nullopt;
    receiver_.reset();
    const auto &signature = functions_.at(function_name(function));
    FunctionInfo result;
    result.id = signature.id;
    result.return_type = signature.return_type;
    if (function.foreign) {
      result.foreign_contracts = function.foreign->contracts;
      if (result.foreign_contracts.empty()) result.foreign_contracts.resize(function.parameters.size());
      if (result.foreign_contracts.size() != function.parameters.size())
        throw DiagnosticError(DiagnosticKind::Semantic, "foreign contract parameter count mismatch", function.span);
      for (std::size_t i = 0; i < result.foreign_contracts.size(); ++i)
        if ((result.foreign_contracts[i].access != ForeignAccess::Unknown || result.foreign_contracts[i].noescape)
            && model_.types.get(signature.parameters[i]).kind != TypeKind::Pointer)
          throw DiagnosticError(DiagnosticKind::Semantic, "foreign memory contract requires a pointer parameter", function.parameters[i].span);
    }
    const bool contracted = std::ranges::any_of(function.attributes, [](const auto& attr) {
      return attr.name == "requires" || attr.name == "ensures";
    });
    unsigned extern_attributes = 0;
    for (const auto &attribute : function.attributes) {
      if (attribute.name == "requires" || attribute.name == "ensures") {
        if (attribute.arguments.size() != 1)
          throw DiagnosticError(DiagnosticKind::Semantic, "@" + attribute.name + " requires one boolean expression", attribute.span);
        continue;
      }
      if (attribute.name == "reads" || attribute.name == "writes" || attribute.name == "read_write" || attribute.name == "noescape") {
        if (!function.foreign || attribute.arguments.empty())
          throw DiagnosticError(DiagnosticKind::Semantic, "memory contract requires an external function and pointer parameter names", attribute.span);
        for (const auto argument : attribute.arguments) {
          const auto& expression = ast_.expr(argument);
          const auto* name = std::get_if<AstNameExpr>(&expression.kind);
          std::size_t index = function.parameters.size();
          if (name) for (std::size_t i = 0; i < function.parameters.size(); ++i)
            if (function.parameters[i].name == name->name) index = i;
          if (index == function.parameters.size() || model_.types.get(signature.parameters[index]).kind != TypeKind::Pointer)
            throw DiagnosticError(DiagnosticKind::Semantic, "memory contract requires a pointer parameter name", expression.span);
          auto& contract = result.foreign_contracts[index];
          if (attribute.name == "noescape") {
            if (contract.noescape) throw DiagnosticError(DiagnosticKind::Semantic, "duplicate noescape contract", expression.span);
            contract.noescape = true;
          } else {
            if (contract.access != ForeignAccess::Unknown) throw DiagnosticError(DiagnosticKind::Semantic, "conflicting or duplicate pointer access contract", expression.span);
            contract.access = attribute.name == "reads" ? ForeignAccess::Read : attribute.name == "writes" ? ForeignAccess::Write : ForeignAccess::ReadWrite;
          }
        }
        continue;
      }
      if (attribute.name == "extern") {
        ++extern_attributes;
        const auto* abi = attribute.arguments.size() == 1 ? std::get_if<AstStringExpr>(&ast_.expr(attribute.arguments[0]).kind) : nullptr;
        if (!function.foreign || !abi || abi->value != "C" || extern_attributes != 1)
          throw DiagnosticError(DiagnosticKind::Semantic, "extern requires exactly one C ABI string: @extern(\"C\")", attribute.span);
        continue;
      }
      if (attribute.name != "inline" && attribute.name != "no_alloc" && attribute.name != "test" && attribute.name != "property") {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "unsupported declaration attribute: " +
                                  attribute.name,
                              attribute.span);
      }
      if (!attribute.arguments.empty()) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "attribute does not accept arguments: " +
                                  attribute.name,
                              attribute.span);
      }
      if (attribute.name == "test" || attribute.name == "property") {
        if (result.test)
          throw DiagnosticError(DiagnosticKind::Semantic, "duplicate test attribute or conflicting @test and @property", attribute.span);
        if (attribute.name == "property") {
          if (function.owner || function.name == "main" || function.parameters.empty()
              || (!contracted && result.return_type != model_.types.void_type()))
            throw DiagnosticError(DiagnosticKind::Semantic,
                "@property requires a top-level function other than main with parameters returning None", attribute.span);
          for (std::size_t i = 0; i < signature.parameters.size(); ++i) {
            auto type = signature.parameters[i];
            if (model_.types.get(type).kind == TypeKind::Vec) type = model_.types.get(type).parameters.front();
            if (type != model_.types.boolean() && !model_.types.is_integer(type))
              throw DiagnosticError(DiagnosticKind::Semantic,
                  "@property inputs must be integers, bool or Vec of these types", function.parameters[i].span);
          }
        } else if (function.owner || !function.parameters.empty() || result.return_type != model_.types.void_type())
          throw DiagnosticError(DiagnosticKind::Semantic, "test requires a top-level function with no parameters returning None", attribute.span);
        result.test = true;
      } else if (attribute.name == "inline")
        result.inline_hint = true;
      else
        result.no_alloc = true;
    }
    for (std::size_t i = 0; i < function.parameters.size(); ++i) {
      const auto &parameter = function.parameters[i];
      check_import_alias(parameter.name, parameter.span);
      const SymbolId symbol{next_symbol_++};
      const auto type = signature.parameters[i];
      if (!locals_.emplace(parameter.name, LocalSymbol{symbol, type}).second) {
        throw DiagnosticError(DiagnosticKind::Semantic,
                              "duplicate parameter: " + parameter.name,
                              parameter.span);
      }
        result.parameters.push_back({symbol, type, model_.types.is_resource(type) ? AccessMode::Let : AccessMode::Inferred});
      if (i == 0 && signature.receiver) receiver_ = symbol;
    }
    if (contracted) {
      auto scalar = [&](TypeId type) { return model_.types.is_integer(type) || type == model_.types.boolean(); };
      if (function.foreign || function.owner || function.name == "main" || function.parameters.empty()
          || (!scalar(result.return_type) && result.return_type != model_.types.void_type()))
        throw DiagnosticError(DiagnosticKind::Semantic,
            "contracts require a concrete top-level function with parameters returning an integer, bool or None", function.span);
      for (const auto& p : result.parameters) {
        const auto& type = model_.types.get(p.type);
        if (!scalar(p.type) && !(type.kind == TypeKind::Vec && scalar(type.parameters.front())))
          throw DiagnosticError(DiagnosticKind::Semantic, "contract inputs must be integers, bool or Vec of these types", function.span);
      }
      if (locals_.contains("result"))
        throw DiagnosticError(DiagnosticKind::Semantic, "'result' is reserved for the contract return value", function.span);
      const SymbolId returned{next_symbol_++};
      model_.contract_results.emplace(result.id, returned);
      result.test = true;
      // Only inspect values. Never execute user functions or side effects
      // while filtering a generated case or checking a postcondition.
      const auto pure = [&](auto&& self, AstExprId id) -> void {
        const auto& expr = ast_.expr(id);
        const auto& kind = expr.kind;
        if (std::holds_alternative<AstIntegerExpr>(kind) || std::holds_alternative<AstBoolExpr>(kind)) return;
        if (const auto* name = std::get_if<AstNameExpr>(&kind); name && locals_.contains(name->name)) return;
        if (const auto* b = std::get_if<AstBinaryExpr>(&kind)) {
          if (b->op != BinaryOp::Divide) { self(self, b->lhs); self(self, b->rhs); return; }
        }
        if (const auto* n = std::get_if<AstNegateExpr>(&kind)) return self(self, n->operand);
        if (const auto* n = std::get_if<AstNotExpr>(&kind)) return self(self, n->operand);
        if (const auto* n = std::get_if<AstBitNotExpr>(&kind)) return self(self, n->operand);
        if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
          const auto* name = std::get_if<AstNameExpr>(&ast_.expr(call->callee).kind);
          if (name && !functions_.contains(name->name) && (name->name == "len" || name->name == "min"
              || name->name == "max" || name->name == "abs")) {
            for (auto arg : call->arguments) self(self, arg);
            return;
          }
        }
        throw DiagnosticError(DiagnosticKind::Semantic,
            "contract requires a pure expression over parameters and (in @ensures) result", expr.span);
      };
      for (const auto& attr : function.attributes) {
        if (attr.name != "requires" && attr.name != "ensures") continue;
        if (attr.name == "ensures" && result.return_type != model_.types.void_type())
          locals_.emplace("result", LocalSymbol{returned, result.return_type});
        const auto condition = attr.arguments.front();
        pure(pure, condition);
        expression(condition, model_.types.boolean());
        locals_.erase("result");
      }
    }
    if (function.foreign && (result.test || result.inline_hint || function.owner || !function.generics.empty() || function.name == "main"))
      throw DiagnosticError(DiagnosticKind::Semantic, "external declarations require a non-generic top-level signature; main/test/inline are not allowed", function.span);
    function_return_ = signature.return_type;
    if (!function.foreign && replay && replay(ast_, result, functions_, model_, next_symbol_)) {
      model_.functions.push_back(std::move(result));
      continue;
    }
    collect_assignments(function.body);
    const auto flow = function.foreign ? 0 : statements(function.body, signature.return_type);
    if ((flow & 1) && signature.return_type != model_.types.void_type())
      throw DiagnosticError(DiagnosticKind::Semantic,
                            "function must return a value on every path",
                            function.span);
    model_.functions.push_back(std::move(result));
  }
  std::map<std::string, std::vector<ForeignParameterContract>> external_contracts;
  for (const auto& function : model_.functions) if (const auto& foreign = ast_.function(function.id).foreign) {
    const auto [previous, inserted] = external_contracts.emplace(foreign->symbol, function.foreign_contracts);
    if (!inserted && previous->second != function.foreign_contracts)
      throw DiagnosticError(DiagnosticKind::Semantic, "conflicting external memory contracts for symbol: " + foreign->symbol, ast_.function(function.id).span);
  }
  pointer_access();
  receiver_effects();
  buffer_access();
  for (const auto& structure : model_.structures) {
    for (const auto& [name, method] : structure.methods) {
      if ((name == "length" && follows(structure.type, "Sized"))
          || (name == "get" && follows(structure.type, "Indexable"))
          || ((name == "length" || name == "get") && follows(structure.type, "Iterable"))) {
        if (model_.functions.at(method.value).parameters.front().access == AccessMode::InOut)
          throw DiagnosticError(DiagnosticKind::Semantic, "sequence query requires a read-only receiver: " + name,
                                ast_.function(method).span);
      }
    }
  }
  task_access();
  if (generics_) model_.generic_method_uses = generics_->method_uses();
  return std::move(model_);
}

} // namespace taipan
