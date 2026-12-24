#include "ir/tir.hpp"
#include "vector.hpp"
#include "taipan/semantic/hosted.hpp"

#include "taipan/support/diagnostic.hpp"
#include <functional>
#include <map>
#include <deque>
#include <algorithm>
#include <limits>

namespace taipan {

TirControlFlow analyze_control_flow(const TirFunction& function) {
  const auto count = function.blocks.size();
  if (count == 0 || function.entry.value >= count) {
    throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR CFG entry", {});
  }
  TirControlFlow flow;
  flow.predecessors.resize(count);
  flow.successors.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    const auto& block = function.blocks[i];
    if (block.id.value != i) {
      throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR block identity", {});
    }
    auto edge = [&](BlockId target) {
      if (target.value >= count) {
        throw DiagnosticError(DiagnosticKind::Internal, "invalid TIR branch target", {});
      }
      flow.successors[i].push_back(target);
      flow.predecessors[target.value].push_back(block.id);
    };
    if (const auto* jump = std::get_if<TirJump>(&block.terminator)) {
      edge(jump->target);
    } else if (const auto* branch = std::get_if<TirBranch>(&block.terminator)) {
      edge(branch->yes);
      edge(branch->no);
    }
  }
  if (!flow.predecessors[function.entry.value].empty()) {
    throw DiagnosticError(DiagnosticKind::Internal, "TIR entry has predecessors", {});
  }
  std::vector<bool> reachable(count);
  std::deque<BlockId> pending{function.entry};
  while (!pending.empty()) {
    const auto id = pending.front();
    pending.pop_front();
    if (reachable[id.value]) continue;
    reachable[id.value] = true;
    for (const auto next : flow.successors[id.value]) pending.push_back(next);
  }
  std::vector<std::size_t> incoming(count);
  for (std::size_t i = 0; i < count; ++i) {
    if (!reachable[i]) {
      throw DiagnosticError(DiagnosticKind::Internal, "unreachable TIR block", {});
    }
    incoming[i] = flow.predecessors[i].size();
    if (incoming[i] == 0) pending.push_back(BlockId{static_cast<std::uint32_t>(i)});
  }
  while (!pending.empty()) {
    const auto id = pending.front();
    pending.pop_front();
    flow.order.push_back(id);
    for (const auto next : flow.successors[id.value]) {
      if (--incoming[next.value] == 0) pending.push_back(next);
    }
  }
  if (flow.order.size() != count) {
    flow.order.clear();
    std::vector<bool> visited(count);
    std::vector<std::pair<BlockId, std::size_t>> stack{{function.entry, 0}};
    visited[function.entry.value] = true;
    while (!stack.empty()) {
      const auto id = stack.back().first;
      auto &next = stack.back().second;
      if (next == flow.successors[id.value].size()) {
        flow.order.push_back(id);
        stack.pop_back();
      } else {
        const auto target = flow.successors[id.value][next++];
        if (!visited[target.value]) {
          visited[target.value] = true;
          stack.emplace_back(target, 0);
        }
      }
    }
    std::reverse(flow.order.begin(), flow.order.end());
  }
  return flow;
}

Tir lower_tir(const Ast &ast, const SemanticModel &semantics, const TirReplay& replay,
              const std::vector<AstFunctionId>& contracts) {
  Tir tir{semantics.types, {}};
  std::uint32_t next_symbol = 0;
  for (const auto &[id, local] : semantics.variables) {
    if (local.symbol.value >= next_symbol) next_symbol = local.symbol.value + 1;
  }
  for (const auto &info : semantics.functions) {
    for (const auto &parameter : info.parameters) {
      if (parameter.symbol.value >= next_symbol)
        next_symbol = parameter.symbol.value + 1;
    }
  }
  for (const auto& [id, arms] : semantics.matches)
    for (const auto& arm : arms) for (const auto& binding : arm.bindings)
      next_symbol = std::max(next_symbol, binding.variable.symbol.value + 1);
  for (const auto& [id, symbol] : semantics.contract_results)
    next_symbol = std::max(next_symbol, symbol.value + 1);
  // Append selected test adapters only for property execution or verification.
  // Both consumers use the same lowered expressions, including short circuiting.
  for (std::size_t index = 0; index < semantics.functions.size() + contracts.size(); ++index) {
    const bool adapter = index >= semantics.functions.size();
    const auto& info = semantics.functions.at(adapter ? contracts[index - semantics.functions.size()].value : index);
    if (!adapter && replay) {
      if (auto cached = replay(info)) {
        tir.functions.push_back(std::move(*cached));
        continue;
      }
    }
    const auto &source = ast.function(info.id);
    TirFunction function;
    function.id = info.id;
    function.name = source.owner ? ast.structure(*source.owner).name + "." + source.name : source.name;
    function.return_type = info.return_type;
    function.entry = BlockId{0};
    function.no_alloc = info.no_alloc;
    function.inline_hint = info.inline_hint;
    function.mutates_receiver = info.mutates_receiver;
    function.foreign_contracts = info.foreign_contracts;
    function.foreign = source.foreign;
    function.blocks.push_back({BlockId{0}, {}, TirReturn{}});
    std::optional<BlockId> current = function.entry;
    auto new_block = [&] {
      const BlockId id{static_cast<std::uint32_t>(function.blocks.size())};
      function.blocks.push_back({id, {}, TirReturn{}});
      return id;
    };
    std::map<SymbolId, PlaceId> places;
    std::map<SymbolId, ValueId> task_sites;
    for (std::size_t i = 0; i < info.parameters.size(); ++i) {
      const auto &parameter = info.parameters[i];
      places.emplace(parameter.symbol, PlaceId{static_cast<std::uint32_t>(
                                           function.places.size())});
      function.places.push_back(
          {parameter.symbol, parameter.type, i, source.parameters.at(i).span, source.parameters.at(i).capture});
      function.parameters.push_back(parameter.type);
      function.parameter_access.push_back(parameter.access);
    }
    if (function.foreign) {
      function.places.clear();
      function.blocks.clear();
      tir.functions.push_back(std::move(function));
      continue;
    }
    struct LockScope {
      ValueId handle, acquisition;
      PlaceId binding;
      bool write;
      Span span;
    };
    struct CleanupScope {
      bool bindings;
      std::vector<ValueId> values;
      std::vector<PlaceId> places;
      std::vector<ValueId> tasks{};
      std::vector<ValueId> executors{};
      std::optional<LockScope> lock{};
    };
    std::vector<CleanupScope> scopes{{true, {}, {}}};
    auto local_place = [&](TirPlace local, bool binding = true) {
      const PlaceId place{static_cast<std::uint32_t>(function.places.size())};
      function.places.push_back(local);
      if (tir.types.is_resource(local.type)) {
        auto scope = scopes.rbegin();
        if (binding) while (!scope->bindings) ++scope;
        scope->places.push_back(place);
      }
      return place;
    };
    auto guard_for = [&](PlaceId place) -> CleanupScope* {
      for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
        if (it->lock && it->lock->binding == place) return &*it;
      return nullptr;
    };
    auto emit_value = [&](TirValueKind kind, TypeId type, Span span, std::vector<ValueId>* retained = nullptr) {
      const ValueId result{static_cast<std::uint32_t>(function.values.size())};
      function.values.push_back({std::move(kind), type, span});
      function.blocks.at(current->value).instructions.push_back(result);
      if (tir.types.is_resource(type)) (retained ? *retained : scopes.back().values).push_back(result);
      if (std::holds_alternative<TirTaskCreate>(function.values.back().kind)
          || std::holds_alternative<TirExecutorCreate>(function.values.back().kind)) {
        auto scope = scopes.rbegin();
        while (!scope->bindings) ++scope;
        if (std::holds_alternative<TirTaskCreate>(function.values.back().kind)) scope->tasks.push_back(result);
        else scope->executors.push_back(result);
      }
      return result;
    };
    auto cleanup_to = [&](std::size_t depth) {
      if (!current) return;
      auto& block = function.blocks.at(current->value);
      for (std::size_t i = scopes.size(); i > depth; --i) {
        const auto& scope = scopes[i - 1];
        if (scope.lock) {
          const auto& lock = *scope.lock;
          std::vector<ValueId> args{lock.handle};
          // A writer may have replaced the original allocation on any path.
          // This read belongs to just this exit, not a shared lexical scope.
          std::vector<ValueId> exit_values;
          const auto payload = function.places.at(lock.binding.value).type;
          if (lock.write) args.push_back(emit_value(TirRead{lock.binding}, payload, lock.span, &exit_values));
          else if (tir.types.is_storage(payload)) args.push_back(lock.acquisition);
          emit_value(TirBuiltinCall{BuiltinId::SyncUnlock, std::move(args)}, tir.types.void_type(), lock.span);
          if (!exit_values.empty())
            block.cleanups.push_back({block.instructions.size(), std::move(exit_values), {}, {}, {}});
        }
        if (scope.values.empty() && scope.places.empty() && scope.tasks.empty() && scope.executors.empty()) continue;
        block.cleanups.push_back({block.instructions.size(),
            {scope.values.rbegin(), scope.values.rend()},
            {scope.places.rbegin(), scope.places.rend()},
            {scope.tasks.rbegin(), scope.tasks.rend()},
            {scope.executors.rbegin(), scope.executors.rend()}});
      }
    };
    auto end_scope = [&] {
      cleanup_to(scopes.size() - 1);
      scopes.pop_back();
    };
    auto write_place = [&](const FieldPlaceInfo& target, ValueId value, Span span) {
      const auto place = places.at(target.root);
      const auto storage_type = function.places.at(place.value).type;
      const bool optional_receiver = tir.types.get(storage_type).kind == TypeKind::Optional && storage_type != target.type;
      if (!target.fields.empty()) {
        auto root = emit_value(TirRead{place}, storage_type, span);
        if (optional_receiver) root = emit_value(TirEnumField{root, 0}, target.type, span);
        std::function<ValueId(ValueId, TypeId, std::size_t)> update = [&](ValueId object, TypeId type, std::size_t depth) {
          const auto index = target.fields[depth];
          auto replacement = value;
          if (depth + 1 < target.fields.size()) {
            const auto child_type = tir.types.get(type).parameters.at(index);
            const auto child = emit_value(TirField{object, index}, child_type, span);
            replacement = update(child, child_type, depth + 1);
          }
          return emit_value(TirUpdateField{object, replacement, index}, type, span);
        };
        value = update(root, target.type, 0);
      }
      if (optional_receiver) value = emit_value(TirEnumConstruct{1, {value}}, storage_type, span);
      function.blocks.at(current->value).instructions.push_back(TirAssign{place, value, span});
    };
    auto return_value = [&](std::optional<ValueId> value, Span span) {
      std::optional<ValueId> receiver;
      if (function.mutates_receiver)
        receiver = emit_value(TirRead{places.at(info.parameters.front().symbol)}, info.parameters.front().type, span);
      auto& block = function.blocks.at(current->value);
      block.terminator = TirReturn{value, receiver};
      const auto first = block.cleanups.size();
      cleanup_to(0);
      // An enclosing with inserts unlock instructions after inner scopes
      // have ended. Keep the return carriers alive through those instructions.
      std::vector<ValueId> retained;
      for (auto i = first; i < block.cleanups.size(); ++i) {
        auto& cleanup = block.cleanups[i];
        if (cleanup.before_instruction == block.instructions.size()) break;
        std::erase_if(cleanup.values, [&](ValueId id) {
          if (id != value && id != receiver) return false;
          retained.push_back(id);
          return true;
        });
      }
      if (!retained.empty())
        block.cleanups.push_back({block.instructions.size(), std::move(retained), {}, {}, {}});
    };
    std::function<ValueId(AstExprId)> expression;
    // Keep a single managed root and the indices, never an interior pointer
    // across argument evaluation. A row escaping this path is a value read.
    struct RowUpdate {
      std::vector<ValueId> path;
      std::optional<PlaceId> record;
    };
    using WriteBack = std::vector<RowUpdate>;
    std::function<ValueId(AstExprId, WriteBack&)> update_target;
    auto vector_path = [&](AstExprId object, WriteBack* writes = nullptr) {
      std::vector<AstExprId> indices;
      while (const auto* index = std::get_if<AstIndexExpr>(&ast.expr(object).kind)) {
        if (!tir.types.is_vec(semantics.expressions.at(index->object).type)) break;
        indices.push_back(index->index);
        object = index->object;
      }
      std::vector<ValueId> path{writes ? update_target(object, *writes) : expression(object)};
      for (auto it = indices.rbegin(); it != indices.rend(); ++it) path.push_back(expression(*it));
      return path;
    };
    // An indexed record is a snapshot. Keep it in a temporary binding so
    // field mutations can commit each containing row, innermost first.
    update_target = [&](AstExprId id, WriteBack& writes) {
      auto base = id;
      std::vector<AstExprId> projections;
      while (true) {
        if (const auto* field = std::get_if<AstMemberExpr>(&ast.expr(base).kind);
            field && semantics.expressions.at(base).field) {
          projections.push_back(base);
          base = field->object;
        } else if (const auto* index = std::get_if<AstIndexExpr>(&ast.expr(base).kind);
                   index && tir.types.is_buffer_array(semantics.expressions.at(index->object).type)) {
          projections.push_back(base);
          base = index->object;
        } else break;
      }
      const auto* index = std::get_if<AstIndexExpr>(&ast.expr(base).kind);
      if (!index || !tir.types.is_vec(semantics.expressions.at(index->object).type)) return expression(id);
      auto path = vector_path(base, &writes);
      const auto type = semantics.expressions.at(base).type;
      const auto span = ast.expr(base).span;
      auto row = emit_value(TirBuiltinCall{BuiltinId::VecRead, path}, type, span);
      writes.push_back({std::move(path), {}});
      if (projections.empty()) return row;
      auto place = local_place({SymbolId{next_symbol++}, type, {}, span}, false);
      writes.back().record = place;
      function.blocks.at(current->value).instructions.push_back(TirAssign{place, row, span});
      row = emit_value(TirRead{place}, type, span);
      for (auto it = projections.rbegin(); it != projections.rend(); ++it) {
        const auto& info = semantics.expressions.at(*it);
        const auto& expr = ast.expr(*it);
        if (const auto* subscript = std::get_if<AstIndexExpr>(&expr.kind))
          row = emit_value(TirArrayIndex{row, expression(subscript->index)}, info.type, expr.span);
        else row = emit_value(TirField{row, *info.field}, info.type, expr.span);
      }
      return row;
    };
    auto pin_view = [&](ValueId object, Span span) {
      const auto source_type = function.values.at(object.value).type;
      if (tir.types.is_view_storage(source_type) || tir.types.is_buffer_array(source_type)) {
        // A view can survive rebinding or a temporary owner's cleanup.
        // Retain the handle only after evaluating all bounds: in a loop a
        // bound can still read the previous view backed by this slot.
        const auto* read = std::get_if<TirRead>(&function.values.at(object.value).kind);
        if (auto* guard = read ? guard_for(read->place) : nullptr) {
          // Pin this version through the guard, even if the binding is
          // replaced. Evaluating bounds cannot rebind the local handle.
          object = emit_value(*read, source_type, span, &guard->values);
        } else {
          const PlaceId slot{static_cast<std::uint32_t>(function.places.size())};
          function.places.push_back({SymbolId{next_symbol++}, source_type, {}, span});
          scopes.front().places.push_back(slot);
          function.blocks.at(current->value).instructions.push_back(TirAssign{slot, object, span});
        }
      }
      return object;
    };
    auto vector_call = [&](AstFunctionId method, const std::vector<ValueId>& path, const std::vector<ValueId>& args,
                           TypeId owner, Span span) {
      return inline_vector_method(method, path, args, tir.types.get(owner).parameters.front(), span,
                                  function, tir.types, current, next_symbol, new_block, emit_value, pin_view);
    };
    auto store_element = [&](std::vector<ValueId> path, ValueId item, Span span) {
      path.push_back(item);
      return emit_value(TirBuiltinCall{BuiltinId::VecWrite, std::move(path)}, tir.types.void_type(), span);
    };
    auto commit_element = [&](WriteBack writes, ValueId item, Span span) {
      for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
        if (it->record)
          item = emit_value(TirRead{*it->record}, function.places.at(it->record->value).type, span);
        store_element(std::move(it->path), item, span);
      }
    };
    expression = [&](AstExprId id) {
      const auto &expr = ast.expr(id);
      const auto &resolved = semantics.expressions.at(id);
      auto finish = [&](ValueId result) {
        if (const auto promotion = semantics.optional_promotions.find(id); promotion != semantics.optional_promotions.end()) {
          const bool none = resolved.type == tir.types.none();
          return emit_value(TirEnumConstruct{none ? 0u : 1u, none ? std::vector<ValueId>{} : std::vector<ValueId>{result}}, promotion->second, expr.span);
        }
        return result;
      };
      TirValueKind kind;
      if (const auto executor = semantics.executors.find(id); executor != semantics.executors.end()) {
        kind = TirExecutorCreate{executor->second.mode,
            executor->second.workers ? std::optional{expression(*executor->second.workers)} : std::nullopt};
      } else if (const auto task = semantics.tasks.find(id); task != semantics.tasks.end()) {
        std::vector<ValueId> arguments;
        for (const auto argument : task->second.arguments) arguments.push_back(expression(argument));
        const auto executor = expression(task->second.executor);
        kind = TirTaskCreate{task->second.function, std::move(arguments), executor};
      } else if (const auto join = semantics.task_joins.find(id); join != semantics.task_joins.end()) {
        const auto receiver = semantics.expressions.at(join->second).symbol.value();
        kind = TirTaskJoin{task_sites.at(receiver), places.at(receiver)};
      } else if (std::holds_alternative<AstAddressExpr>(expr.kind)) {
        const auto& target = semantics.addresses.at(id);
        kind = TirAddress{places.at(target.root), target.fields};
      } else if (const auto* pointer = std::get_if<AstDereferenceExpr>(&expr.kind)) {
        const auto operand = expression(pointer->operand);
        if (tir.types.is_box(function.values.at(operand.value).type))
          kind = TirBuiltinCall{BuiltinId::BoxGet, {operand}};
        else
          kind = TirLoad{operand};
      } else if (const auto* propagation = std::get_if<AstPropagateExpr>(&expr.kind)) {
        const auto input = expression(propagation->operand);
        const auto tag = emit_value(TirTag{input}, tir.types.u32(), expr.span);
        const auto zero = emit_value(TirInteger{0}, tir.types.u32(), expr.span);
        const auto ok = emit_value(TirBinary{BinaryOp::Equal, tag, zero}, tir.types.boolean(), expr.span);
        const auto success = new_block(), failure = new_block();
        function.blocks.at(current->value).terminator = TirBranch{ok, success, failure};

        // Only the error path owns these temporaries. Rewrap the same E since
        // the enclosing function can have a different success type.
        current = failure;
        scopes.push_back({false, {}, {}});
        const auto error_type = tir.types.get(function.return_type).parameters.at(1);
        const auto error = emit_value(TirEnumField{input, 1}, error_type, expr.span);
        const auto result = emit_value(TirEnumConstruct{1, {error}}, function.return_type, expr.span);
        return_value(result, expr.span);
        scopes.pop_back();

        current = success;
        kind = TirEnumField{input, 0};
      } else if (const auto constructor = semantics.enum_constructors.find(id); constructor != semantics.enum_constructors.end()) {
        std::vector<ValueId> arguments;
        if (const auto* call = std::get_if<AstCallExpr>(&expr.kind))
          for (const auto arg : call->arguments) arguments.push_back(expression(arg));
        else if (const auto* fields = std::get_if<AstArrayExpr>(&expr.kind))
          for (const auto arg : fields->elements) arguments.push_back(expression(arg));
        kind = TirEnumConstruct{constructor->second.variant, std::move(arguments)};
      } else if (std::holds_alternative<AstNoneExpr>(expr.kind)) kind = TirNone{};
      else if (const auto* test = std::get_if<AstIsNoneExpr>(&expr.kind)) {
        const auto operand = expression(test->operand);
        const auto operand_type = function.values.at(operand.value).type;
        if (tir.types.get(operand_type).kind == TypeKind::Optional) {
          const auto tag = emit_value(TirTag{operand}, tir.types.u32(), expr.span);
          const auto zero = emit_value(TirInteger{0}, tir.types.u32(), expr.span);
          kind = TirBinary{test->negated ? BinaryOp::NotEqual : BinaryOp::Equal, tag, zero};
        } else kind = TirBool{(operand_type == tir.types.none()) != test->negated};
      } else if (const auto *value = std::get_if<AstIntegerExpr>(&expr.kind)) {
        if (tir.types.is_float(semantics.expressions.at(id).type)) kind = TirFloat{value->text};
        else kind = TirInteger{semantics.integer_literals.at(id)};
      } else if (const auto *value = std::get_if<AstCharExpr>(&expr.kind))
        kind = TirChar{value->value};
      else if (const auto* value = std::get_if<AstStringExpr>(&expr.kind)) {
        if (resolved.type == tir.types.buffer()) {
          const auto size = emit_value(TirInteger{value->value.size()}, tir.types.i64(), expr.span);
          const auto bytes = emit_value(TirStringLiteral{value->value}, tir.types.string_literal(), expr.span);
          kind = TirBuiltinCall{BuiltinId::BufferCreate, {size, bytes}};
        } else kind = TirStringLiteral{value->value};
      } else if (const auto* value = std::get_if<AstFloatExpr>(&expr.kind))
        kind = TirFloat{value->text};
      else if (const auto* value = std::get_if<AstNegateExpr>(&expr.kind))
        kind = TirNegate{expression(value->operand)};
      else if (const auto* value = std::get_if<AstBitNotExpr>(&expr.kind))
        kind = TirBitNot{expression(value->operand)};
      else if (const auto* array = std::get_if<AstArrayExpr>(&expr.kind)) {
        if (tir.types.is_vec(resolved.type)) {
          // A folded value carries only initialized elements and its logical
          // capacity. Rebuild fresh owners through the same Storage contract.
          const auto vec = emit_value(TirBuiltinCall{BuiltinId::VecCreate, {}}, resolved.type, expr.span);
          const auto capacity = array->capacity.value_or(array->elements.size());
          if (capacity) {
            const auto size = emit_value(TirInteger{capacity}, tir.types.i64(), expr.span);
            emit_value(TirBuiltinCall{BuiltinId::StorageReallocate, {vec, size}}, tir.types.void_type(), expr.span);
          }
          for (auto item : array->elements) {
            // The store copies static bytes, so literals need no cleanup slot.
            const auto* text = std::get_if<AstStringExpr>(&ast.expr(item).kind);
            const auto field = text && semantics.expressions.at(item).type == tir.types.string()
                ? emit_value(TirStringLiteral{text->value}, tir.types.string_literal(), expr.span)
                : expression(item);
            emit_value(TirBuiltinCall{BuiltinId::StorageInitialize, {vec, field}}, tir.types.void_type(), expr.span);
          }
          return finish(vec);
        }
        std::vector<ValueId> elements;
        for (const auto value : array->elements) elements.push_back(expression(value));
        kind = TirArray{std::move(elements)};
      } else if (const auto* value = std::get_if<AstIndexExpr>(&expr.kind)) {
        const auto source_type = semantics.expressions.at(value->object).type;
        if (tir.types.get(source_type).kind == TypeKind::Vec) {
          const auto path = vector_path(value->object);
          return finish(vector_call(prelude::vector().methods.at("get"), path,
                                    {expression(value->index)}, source_type, expr.span));
        }
        if (tir.types.is_element_storage(source_type)) kind = TirBuiltinCall{BuiltinId::VecRead, vector_path(id)};
        else {
          const auto object = expression(value->object), index = expression(value->index);
          if (tir.types.is_collection(source_type)) kind = TirBuiltinCall{BuiltinId::MapRead, {object, index}};
          else if (tir.types.get(source_type).kind == TypeKind::Slice) kind = TirSliceIndex{object, index};
          else if (tir.types.get(source_type).kind == TypeKind::Array) kind = TirArrayIndex{object, index};
          else kind = TirBuiltinCall{BuiltinId::StringIndex, {object, index}};
        }
      }
      else if (const auto* value = std::get_if<AstSliceExpr>(&expr.kind)) {
        if (tir.types.get(resolved.type).kind == TypeKind::Slice) {
          auto path = tir.types.is_vec(semantics.expressions.at(value->object).type)
              ? vector_path(value->object) : std::vector<ValueId>{expression(value->object)};
          auto object = path.front();
          path.erase(path.begin());
          const auto start = value->start ? std::optional{expression(*value->start)} : std::nullopt;
          const auto stop = value->stop ? std::optional{expression(*value->stop)} : std::nullopt;
          const auto step = value->step ? std::optional{expression(*value->step)} : std::nullopt;
          object = pin_view(object, expr.span);
          kind = TirSlice{object, start, stop, step, std::move(path)};
        } else {
          std::vector<ValueId> arguments{expression(value->object)};
          std::int64_t flags = 0;
          unsigned bit = 1;
          for (const auto item : {value->start, value->stop, value->step}) {
            if (item) { flags |= bit; arguments.push_back(expression(*item)); }
            else arguments.push_back(emit_value(TirInteger{0}, tir.types.i64(), expr.span));
            bit <<= 1;
          }
          arguments.push_back(emit_value(TirInteger{flags}, tir.types.u32(), expr.span));
          kind = TirBuiltinCall{BuiltinId::StringSlice, std::move(arguments)};
        }
      }
      else if (const auto *value = std::get_if<AstBoolExpr>(&expr.kind))
        kind = TirBool{value->value};
      else if (std::holds_alternative<AstNameExpr>(expr.kind) &&
               resolved.symbol) {
        const auto place = places.at(*resolved.symbol);
        if (const auto narrow = semantics.narrowed_reads.find(id); narrow != semantics.narrowed_reads.end()) {
          const auto original = emit_value(TirRead{place}, narrow->second, expr.span);
          if (resolved.type == tir.types.none()) kind = TirNone{};
          else kind = TirEnumField{original, 0};
        } else kind = TirRead{place};
      }
      else if (const auto* value = std::get_if<AstMemberExpr>(&expr.kind))
        kind = TirField{expression(value->object), resolved.field.value()};
      else if (const auto *value = std::get_if<AstNotExpr>(&expr.kind)) {
        const auto operand = expression(value->operand);
        const auto zero = emit_value(TirBool{false}, tir.types.boolean(), expr.span);
        kind = TirBinary{BinaryOp::Equal, operand, zero};
      } else if (const auto *value = std::get_if<AstBinaryExpr>(&expr.kind);
                 value && (value->op == BinaryOp::And || value->op == BinaryOp::Or)) {
        const auto lhs = expression(value->lhs);
        const auto source_block = *current;
        const auto rhs_block = new_block();
        const auto short_block = new_block();
        const auto merge = new_block();
        const PlaceId result{static_cast<std::uint32_t>(function.places.size())};
        function.places.push_back(
            {SymbolId{next_symbol++}, tir.types.boolean(), {}, expr.span});
        const bool conjunction = value->op == BinaryOp::And;
        function.blocks.at(source_block.value).terminator = TirBranch{
            lhs, conjunction ? rhs_block : short_block,
            conjunction ? short_block : rhs_block};
        current = short_block;
        function.blocks.at(current->value).instructions.push_back(
            TirAssign{result, lhs, expr.span});
        function.blocks.at(current->value).terminator = TirJump{merge};
        current = rhs_block;
        const auto rhs = expression(value->rhs);
        function.blocks.at(current->value).instructions.push_back(
            TirAssign{result, rhs, expr.span});
        function.blocks.at(current->value).terminator = TirJump{merge};
        current = merge;
        kind = TirRead{result};
      } else if (const auto *value = std::get_if<AstBinaryExpr>(&expr.kind)) {
        const auto lhs = expression(value->lhs);
        const auto rhs = expression(value->rhs);
        if (resolved.builtin) kind = TirBuiltinCall{*resolved.builtin, {lhs, rhs}};
        else kind = TirBinary{value->op, lhs, rhs};
      } else if (const auto *value = std::get_if<AstCallExpr>(&expr.kind)) {
        const auto &callee = semantics.expressions.at(value->callee);
        std::vector<ValueId> arguments;
        WriteBack write_back;
        if (callee.receiver_call) {
          const auto object = std::get<AstMemberExpr>(ast.expr(value->callee).kind).object;
          if (callee.vector_method) {
            const auto method = *callee.vector_method;
            const auto path = vector_path(object, prelude::vector().writes(method) ? &write_back : nullptr);
            for (const auto argument : value->arguments) arguments.push_back(expression(argument));
            const auto result = vector_call(method, path, arguments, semantics.expressions.at(object).type, expr.span);
            commit_element(std::move(write_back), path.front(), expr.span);
            return finish(result);
          }
          if (callee.builtin == BuiltinId::VecPop
              || callee.builtin == BuiltinId::StorageInitialize || callee.builtin == BuiltinId::StorageReallocate
              || callee.builtin == BuiltinId::StorageRelease)
            arguments = vector_path(object, &write_back);
          else if (callee.builtin == BuiltinId::StorageCapacity)
            arguments = vector_path(object);
          else if (callee.builtin == BuiltinId::BufferWrite)
            arguments.push_back(update_target(object, write_back));
          else arguments.push_back(expression(object));
        }
        const auto* hosted = callee.builtin ? hosted_function(*callee.builtin) : nullptr;
        if (callee.builtin == BuiltinId::VecLength) {
          const auto object = value->arguments.at(0);
          const auto owner = semantics.expressions.at(object).type;
          arguments = vector_path(object);
          if (tir.types.get(owner).kind == TypeKind::Vec)
            return finish(vector_call(prelude::vector().methods.at("length"), arguments, {}, owner, expr.span));
        }
        else for (const auto argument : value->arguments) {
          auto input = expression(argument);
          // Normalize each operand before evaluating the next one. In particular,
          // an out-of-range u64 must fail before a later argument's side effects.
          if (hosted) {
            const auto target = hosted->input_type(tir.types, arguments.size());
            if (function.values.at(input.value).type != target) {
              const auto conversion = target == tir.types.i64() ? BuiltinId::IntConvert : BuiltinId::FloatConvert;
              input = emit_value(TirBuiltinCall{conversion, {input}}, target, ast.expr(argument).span);
            }
          }
          arguments.push_back(input);
        }
        if (callee.builtin == BuiltinId::RandomRandrange) {
          if (arguments.size() == 1)
            arguments.insert(arguments.begin(), emit_value(TirInteger{0}, tir.types.i64(), expr.span));
          if (arguments.size() == 2)
            arguments.push_back(emit_value(TirInteger{1}, tir.types.i64(), expr.span));
        }
        if (callee.builtin == BuiltinId::PathJoin && arguments.size() > 2) {
          auto prefix = arguments.front();
          for (std::size_t i = 1; i + 1 < arguments.size(); ++i)
            prefix = emit_value(TirBuiltinCall{BuiltinId::PathJoin, {prefix, arguments[i]}}, tir.types.string(), expr.span);
          arguments = {prefix, arguments.back()};
        }
        // Preserve evaluation order, then canonicalize keyword-only tolerances.
        if (callee.builtin == BuiltinId::MathIsclose) {
          const auto tolerance = [&](std::string_view name, const char* fallback) {
            for (std::size_t i = 2; i < value->arguments.size(); ++i)
              if (value->argument_names.at(i) == name) return arguments.at(i);
            return emit_value(TirFloat{fallback}, tir.types.f64(), expr.span);
          };
          arguments = {arguments[0], arguments[1], tolerance("rel_tol", "1e-9"), tolerance("abs_tol", "0.0")};
        }
        // str(existing) preserves the same logical value and its lifetime.
        if (callee.builtin == BuiltinId::StringConvert) {
          if (arguments.empty()) return finish(emit_value(TirStringLiteral{""}, resolved.type, expr.span));
          const auto source = function.values.at(arguments.front().value).type;
          if (source == tir.types.string()) return finish(arguments.front());
          if (source == tir.types.none()) return finish(emit_value(TirStringLiteral{"None"}, resolved.type, expr.span));
        }
        // Normalize s.remove(sub) to s.replace(sub, "") before memory analysis.
        if (callee.builtin == BuiltinId::StringReplace && arguments.size() == 2)
          arguments.push_back(emit_value(TirStringLiteral{""}, tir.types.string(), expr.span));
        if (!write_back.empty()) {
          const auto item = arguments.front();
          const auto result = emit_value(TirBuiltinCall{*callee.builtin, std::move(arguments)}, resolved.type, expr.span);
          commit_element(std::move(write_back), item, expr.span);
          return finish(result);
        }
        if (callee.constructor)
          kind = TirConstruct{std::move(arguments), semantics.constructors.at(id).fields};
        else if (callee.builtin)
          kind = TirBuiltinCall{*callee.builtin, std::move(arguments), callee.type_argument};
        else {
          // Convert only after all arguments have evaluated. A later argument
          // may return early via try, before any temporary has been allocated.
          const auto target = callee.function.value();
          const auto& foreign = ast.function(target).foreign;
          if (foreign && foreign->bridge) {
            for (std::size_t i = 0; i < arguments.size(); ++i)
              if (foreign->c_strings.at(i) && function.values.at(arguments[i].value).type == tir.types.string())
                arguments[i] = emit_value(TirBuiltinCall{BuiltinId::CString, {arguments[i]}},
                    semantics.functions.at(target.value).parameters.at(i).type, expr.span);
          }
          kind = TirCall{target, std::move(arguments)};
        }
        if (const auto target = semantics.receiver_writes.find(id); target != semantics.receiver_writes.end()) {
          const auto result = emit_value(std::move(kind), resolved.type, expr.span);
          const auto receiver_type = semantics.functions.at(callee.function->value).parameters.front().type;
          const auto receiver = emit_value(TirReceiver{result}, receiver_type, expr.span);
          write_place(target->second, receiver, expr.span);
          return finish(result);
        }
      } else {
        throw DiagnosticError(DiagnosticKind::Internal,
                              "function value used outside direct call",
                              expr.span);
      }
      return finish(emit_value(std::move(kind), resolved.type, expr.span));
    };
    struct LoopTargets {
      std::function<BlockId()> continue_to;
      std::function<BlockId()> break_to;
      std::size_t cleanup_depth;
    };
    std::vector<LoopTargets> loops;
    auto assign_place = [&](PlaceId place, ValueId value, Span span) {
      const auto type = function.places.at(place.value).type;
      if (auto* guard = tir.types.is_storage(type) ? guard_for(place) : nullptr) {
        if (const auto* read = std::get_if<TirRead>(&function.values.at(value.value).kind);
            read && read->place == place) return;
        value = emit_value(TirBuiltinCall{BuiltinId::SyncReplace, {guard->lock->handle, value}}, type, span);
      }
      function.blocks.at(current->value).instructions.push_back(TirAssign{place, value, span});
    };
    auto jump = [&](BlockId target) {
      function.blocks.at(current->value).terminator = TirJump{target};
    };
    std::function<void(const std::vector<AstStmtId>&)> statements = [&](const auto& body) {
      scopes.push_back({true, {}, {}});
      for (const auto id : body) {
        // Full-statement temporaries must not pin replaced resources until
        // function exit. Named bindings belong to the surrounding block.
        scopes.push_back({false, {}, {}});
        const auto &stmt = ast.stmt(id);
        if (const auto* region = std::get_if<AstUnsafeStmt>(&stmt.kind)) {
          statements(region->body);
        } else if (const auto* guard = std::get_if<AstWithStmt>(&stmt.kind)) {
          const auto& local = semantics.variables.at(id);
          const auto payload = expression(guard->context);
          const auto binding = local_place({local.symbol, local.type, {}, stmt.span}, false);
          places.emplace(local.symbol, binding);
          assign_place(binding, payload, stmt.span);
          // Keep the original receiver alive even if its source binding is replaced.
          const auto& acquire = std::get<TirBuiltinCall>(function.values.at(payload.value).kind);
          const bool write = acquire.builtin == BuiltinId::SyncWrite;
          scopes.back().lock = LockScope{acquire.arguments.at(0), payload, binding, write, stmt.span};
          if (write && tir.types.is_storage(local.type)) {
            // The binding now owns the writer's active version. A replaced
            // version needs to survive only if another carrier pins it.
            std::erase(scopes.back().values, payload);
            auto& block = function.blocks.at(current->value);
            block.cleanups.push_back({block.instructions.size(), {payload}, {}, {}, {}});
          }
          statements(guard->body);
        } else if (const auto* store = std::get_if<AstPointerAssignStmt>(&stmt.kind)) {
          WriteBack write_back;
          const auto pointer = tir.types.is_box(semantics.expressions.at(store->pointer).type)
              ? update_target(store->pointer, write_back) : expression(store->pointer);
          const auto value = expression(store->value);
          if (tir.types.is_box(function.values.at(pointer.value).type)) {
            emit_value(TirBuiltinCall{BuiltinId::BoxSet, {pointer, value}}, tir.types.void_type(), stmt.span);
            if (!write_back.empty()) commit_element(std::move(write_back), pointer, stmt.span);
          } else
            function.blocks.at(current->value).instructions.push_back(TirStore{pointer, value, stmt.span});
        } else if (const auto *variable = std::get_if<AstVariableStmt>(&stmt.kind)) {
          const auto &local = semantics.variables.at(id);
          const auto value = expression(variable->initializer);
          if (std::holds_alternative<TirTaskCreate>(function.values.at(value.value).kind))
            task_sites.emplace(local.symbol, value);
          const auto place = local_place({local.symbol, local.type, {}, stmt.span});
          places.emplace(local.symbol, place);
          function.blocks.at(current->value).instructions.push_back(TirAssign{place, value, stmt.span});
        } else if (const auto *assign = std::get_if<AstAssignStmt>(&stmt.kind)) {
          const auto &local = semantics.assignments.at(id);
          const auto value = expression(assign->value);
          assign_place(places.at(local.symbol), value, stmt.span);
        } else if (const auto* assign = std::get_if<AstFieldAssignStmt>(&stmt.kind)) {
          auto value = expression(assign->value);
          if (const auto* index = std::get_if<AstIndexExpr>(&ast.expr(assign->target).kind);
              index && tir.types.is_collection(semantics.expressions.at(index->object).type)) {
            emit_value(TirBuiltinCall{BuiltinId::MapWrite, {expression(index->object), expression(index->index), value}},
                       tir.types.void_type(), stmt.span);
            end_scope();
            continue;
          }
          if (const auto* index = std::get_if<AstIndexExpr>(&ast.expr(assign->target).kind);
              index && tir.types.is_vec(semantics.expressions.at(index->object).type)) {
            WriteBack writes;
            auto path = vector_path(assign->target, &writes);
            const auto owner = semantics.expressions.at(index->object).type;
            if (tir.types.get(owner).kind == TypeKind::Vec) {
              const auto subscript = path.back();
              path.pop_back();
              vector_call(prelude::vector().methods.at("set"), path, {subscript, value}, owner, stmt.span);
            } else store_element(std::move(path), value, stmt.span);
            commit_element(std::move(writes), value, stmt.span);
            end_scope();
            continue;
          }
          if (const auto indexed = semantics.array_assignments.find(id); indexed != semantics.array_assignments.end()) {
            const auto& path = indexed->second;
            WriteBack write;
            const auto root = update_target(path.root, write);
            std::function<ValueId(ValueId, std::size_t)> update = [&](ValueId object, std::size_t depth) {
              const auto& projection = path.projections[depth];
              const auto index = projection.index ? std::optional{expression(*projection.index)} : std::nullopt;
              const auto object_type = function.values.at(object.value).type;
              auto child = value;
              if (depth + 1 < path.projections.size()) {
                const auto previous = index ? emit_value(TirArrayIndex{object, *index}, projection.type, projection.span)
                    : emit_value(TirField{object, projection.field}, projection.type, projection.span);
                child = update(previous, depth + 1);
              }
              return index ? emit_value(TirArrayUpdate{object, *index, child}, object_type, projection.span)
                  : emit_value(TirUpdateField{object, child, projection.field}, object_type, projection.span);
            };
            value = update(root, 0);
            if (!write.empty()) {
              commit_element(std::move(write), value, stmt.span);
              end_scope();
              continue;
            }
          }
          write_place(semantics.field_assignments.at(id), value, stmt.span);
        } else if (const auto *expr = std::get_if<AstExprStmt>(&stmt.kind)) {
          (void)expression(expr->value);
        } else if (const auto* branch = std::get_if<AstIfStmt>(&stmt.kind)) {
          scopes.push_back({false, {}, {}});
          const auto condition = expression(branch->condition);
          end_scope();
          const auto source_block = *current;
          const auto yes = new_block();
          const auto no = new_block();
          function.blocks.at(source_block.value).terminator = TirBranch{condition, yes, no};
          current = yes;
          statements(branch->yes);
          const auto yes_exit = current;
          current = no;
          statements(branch->no);
          const auto no_exit = current;
          current.reset();
          if (yes_exit || no_exit) {
            const auto merge = new_block();
            if (yes_exit) function.blocks.at(yes_exit->value).terminator = TirJump{merge};
            if (no_exit) function.blocks.at(no_exit->value).terminator = TirJump{merge};
            current = merge;
          }
        } else if (const auto* match = std::get_if<AstMatchStmt>(&stmt.kind)) {
          const auto object = expression(match->value);
          const auto object_type = function.values.at(object.value).type;
          std::optional<BlockId> merge;
          const auto& arms = semantics.matches.at(id);
          for (std::size_t i = 0; i < arms.size(); ++i) {
            const auto& arm = arms[i];
            std::optional<BlockId> next;
            if (arm.tag && i + 1 < arms.size()) {
              ValueId condition;
              if (tir.types.is_sum(object_type)) {
                const auto tag = emit_value(TirTag{object}, tir.types.u32(), stmt.span);
                const auto expected = emit_value(TirInteger{*arm.tag}, tir.types.u32(), stmt.span);
                condition = emit_value(TirBinary{BinaryOp::Equal, tag, expected}, tir.types.boolean(), stmt.span);
              } else {
                const auto expected = emit_value(TirBool{*arm.tag != 0}, tir.types.boolean(), stmt.span);
                condition = emit_value(TirBinary{BinaryOp::Equal, object, expected}, tir.types.boolean(), stmt.span);
              }
              const auto entry = new_block();
              next = new_block();
              function.blocks.at(current->value).terminator = TirBranch{condition, entry, *next};
              current = entry;
            }
            scopes.push_back({true, {}, {}});
            for (const auto& binding : arm.bindings) {
              const auto place = local_place({binding.variable.symbol, binding.variable.type, {}, binding.span});
              places.emplace(binding.variable.symbol, place);
              const auto value = binding.field ? emit_value(TirEnumField{object, *binding.field}, binding.variable.type, binding.span) : object;
              assign_place(place, value, binding.span);
            }
            statements(match->arms[i].body);
            end_scope();
            if (current) {
              if (!merge) merge = new_block();
              jump(*merge);
            }
            current = next;
          }
          current = merge;
        } else if (const auto *loop = std::get_if<AstWhileStmt>(&stmt.kind)) {
          const auto header = new_block();
          function.blocks.at(current->value).terminator = TirJump{header};
          current = header;
          scopes.push_back({false, {}, {}});
          const auto condition = expression(loop->condition);
          end_scope();
          const auto condition_exit = *current;
          const auto body = new_block();
          const auto exit = new_block();
          function.blocks.at(condition_exit.value).terminator = TirBranch{condition, body, exit};
          std::optional<BlockId> broken;
          loops.push_back({[&] { return header; }, [&] {
            if (!broken) broken = new_block();
            return *broken;
          }, scopes.size()});
          current = body;
          statements(loop->body);
          if (current) function.blocks.at(current->value).terminator = TirJump{header};
          loops.pop_back();
          current = exit;
          statements(loop->otherwise);
          if (broken) {
            if (current) jump(*broken);
            current = broken;
          }
        } else if (const auto *loop = std::get_if<AstForStmt>(&stmt.kind)) {
          if (const auto array = semantics.array_iterations.find(loop->iterable); array != semantics.array_iterations.end()) {
            const auto saved = expression(loop->iterable);
            const StructInfo* sequence = nullptr;
            if (tir.types.get(array->second).kind == TypeKind::Struct)
              for (const auto& structure : semantics.structures)
                if (structure.type == array->second) sequence = &structure;
            const auto element = sequence ? semantics.functions.at(sequence->methods.at("get").value).return_type
                                          : tir.types.get(array->second).parameters.front();
            const auto span = ast.expr(loop->iterable).span;
            const auto zero = emit_value(TirInteger{0}, tir.types.i64(), span);
            const bool slice = tir.types.get(array->second).kind == TypeKind::Slice;
            const bool vec = tir.types.is_vec(array->second);
            const bool standard = tir.types.get(array->second).kind == TypeKind::Vec;
            const auto length = standard ? vector_call(prelude::vector().methods.at("length"), {saved}, {}, array->second, span)
                : sequence ? emit_value(TirCall{sequence->methods.at("length"), {saved}}, tir.types.i64(), span)
                : (slice || vec) ? emit_value(TirBuiltinCall{vec ? BuiltinId::VecLength : BuiltinId::Length, {saved}}, tir.types.i64(), span)
                : emit_value(TirInteger{*tir.types.get(array->second).array_length}, tir.types.i64(), span);
            const PlaceId counter{static_cast<std::uint32_t>(function.places.size())};
            function.places.push_back({SymbolId{next_symbol++}, tir.types.i64(), {}, span});
            assign_place(counter, zero, span);
            PlaceId target;
            if (const auto local = semantics.variables.find(id); local != semantics.variables.end()) {
              target = local_place({local->second.symbol, element, {}, stmt.span}, false);
              places.emplace(local->second.symbol, target);
            } else target = places.at(semantics.assignments.at(id).symbol);
            const auto header = new_block(), body_entry = new_block(), exhausted = new_block();
            jump(header);
            current = header;
            const auto index = emit_value(TirRead{counter}, tir.types.i64(), span);
            const auto condition = emit_value(TirBinary{BinaryOp::Less, index, length}, tir.types.boolean(), span);
            function.blocks.at(current->value).terminator = TirBranch{condition, body_entry, exhausted};
            std::optional<BlockId> advance, broken;
            auto advance_to = [&] { if (!advance) advance = new_block(); return *advance; };
            loops.push_back({advance_to, [&] { if (!broken) broken = new_block(); return *broken; }, scopes.size()});
            current = body_entry;
            assign_place(target, standard ? vector_call(prelude::vector().methods.at("get"), {saved}, {index}, array->second, span)
                : sequence ? emit_value(TirCall{sequence->methods.at("get"), {saved, index}}, element, span)
                : vec ? emit_value(TirBuiltinCall{BuiltinId::VecRead, {saved, index}}, element, span)
                : slice ? emit_value(TirSliceIndex{saved, index}, element, span)
                : emit_value(TirArrayIndex{saved, index}, element, span), stmt.span);
            statements(loop->body);
            if (current) jump(advance_to());
            loops.pop_back();
            if (advance) {
              current = advance;
              const auto previous = emit_value(TirRead{counter}, tir.types.i64(), span);
              const auto one = emit_value(TirInteger{1}, tir.types.i64(), span);
              assign_place(counter, emit_value(TirBinary{BinaryOp::Add, previous, one}, tir.types.i64(), span), span);
              jump(header);
            }
            current = exhausted;
            statements(loop->otherwise);
            if (broken) { if (current) jump(*broken); current = broken; }
            end_scope();
            continue;
          }
          const auto& range = semantics.ranges.at(loop->iterable);
          const auto type = range.element_type;
          const auto span = ast.expr(loop->iterable).span;
          std::vector<ValueId> arguments;
          for (const auto argument : range.arguments) arguments.push_back(expression(argument));
          auto integer = [&](std::uint64_t value) { return emit_value(TirInteger{value}, type, span); };
          auto binary = [&](BinaryOp op, ValueId lhs, ValueId rhs, TypeId result) {
            return emit_value(TirBinary{op, lhs, rhs}, result, span);
          };
          const auto zero = integer(0);
          const auto start = arguments.size() == 1 ? zero : arguments[0];
          const auto stop = arguments.size() == 1 ? arguments[0] : arguments[1];
          const auto step = arguments.size() == 3 ? arguments[2] : integer(1);
          if (range.check_step)
            (void)emit_value(TirBuiltinCall{BuiltinId::CheckRangeStep, {step}}, tir.types.void_type(), span);
          const auto positive = binary(BinaryOp::Greater, step, zero, tir.types.boolean());
          const PlaceId counter{static_cast<std::uint32_t>(function.places.size())};
          function.places.push_back({SymbolId{next_symbol++}, type, {}, span});
          assign_place(counter, start, span);
          PlaceId target;
          if (const auto local = semantics.variables.find(id); local != semantics.variables.end()) {
            target = local_place({local->second.symbol, type, {}, stmt.span}, false);
            places.emplace(local->second.symbol, target);
          } else target = places.at(semantics.assignments.at(id).symbol);
          const auto header = new_block();
          const auto ascending = new_block();
          const auto descending = new_block();
          const auto body_entry = new_block();
          const auto exhausted = new_block();
          jump(header);
          current = header;
          const auto item = emit_value(TirRead{counter}, type, span);
          function.blocks.at(current->value).terminator = TirBranch{positive, ascending, descending};
          current = ascending;
          const auto below = binary(BinaryOp::Less, item, stop, tir.types.boolean());
          function.blocks.at(current->value).terminator = TirBranch{below, body_entry, exhausted};
          current = descending;
          const auto above = binary(BinaryOp::Greater, item, stop, tir.types.boolean());
          function.blocks.at(current->value).terminator = TirBranch{above, body_entry, exhausted};
          std::optional<BlockId> advance, broken;
          auto advance_to = [&] { if (!advance) advance = new_block(); return *advance; };
          loops.push_back({advance_to, [&] { if (!broken) broken = new_block(); return *broken; }, scopes.size()});
          current = body_entry;
          assign_place(target, item, stmt.span);
          statements(loop->body);
          if (current) jump(advance_to());
          loops.pop_back();
          if (advance) {
            current = advance;
            const auto value = emit_value(TirRead{counter}, type, span);
            const auto up = new_block(), down = new_block(), increment = new_block();
            function.blocks.at(current->value).terminator = TirBranch{positive, up, down};
            const auto width = tir.types.integer_width(type);
            const bool sign = tir.types.integer_signed(type);
            const auto maximum = sign ? (UINT64_C(1) << (width - 1)) - 1 : width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1;
            const auto minimum = sign ? UINT64_C(1) << (width - 1) : 0;
            current = up;
            const auto upper = integer(maximum);
            const auto limit_up = binary(BinaryOp::Subtract, upper, step, type);
            const auto over = binary(BinaryOp::Greater, value, limit_up, tir.types.boolean());
            function.blocks.at(current->value).terminator = TirBranch{over, exhausted, increment};
            current = down;
            const auto lower = integer(minimum);
            const auto limit_down = binary(BinaryOp::Subtract, lower, step, type);
            const auto under = binary(BinaryOp::Less, value, limit_down, tir.types.boolean());
            function.blocks.at(current->value).terminator = TirBranch{under, exhausted, increment};
            current = increment;
            assign_place(counter, binary(BinaryOp::Add, value, step, type), span);
            jump(header);
          }
          current = exhausted;
          statements(loop->otherwise);
          if (broken) {
            if (current) jump(*broken);
            current = broken;
          }
        } else if (std::holds_alternative<AstBreakStmt>(stmt.kind) || std::holds_alternative<AstContinueStmt>(stmt.kind)) {
          const auto target = std::holds_alternative<AstBreakStmt>(stmt.kind)
                                ? loops.back().break_to() : loops.back().continue_to();
          cleanup_to(loops.back().cleanup_depth);
          jump(target);
          current.reset();
        } else {
          std::optional<ValueId> value;
          const auto &returned = std::get<AstReturnStmt>(stmt.kind);
          if (returned.value) value = expression(*returned.value);
          return_value(value, stmt.span);
          current.reset();
        }
        end_scope();
      }
      end_scope();
    };
    if (adapter) {
      function.id = AstFunctionId{static_cast<std::uint32_t>(index)};
      function.name = ".contract." + source.name;
      function.return_type = tir.types.boolean();
      function.no_alloc = false;
      for (const auto& attr : source.attributes) if (attr.name == "requires") {
        const auto condition = expression(attr.arguments.front());
        const auto accepted = new_block(), skipped = new_block();
        function.blocks.at(current->value).terminator = TirBranch{condition, accepted, skipped};
        current = skipped;
        return_value(emit_value(TirBool{false}, tir.types.boolean(), attr.span), attr.span);
        current = accepted;
      }
      std::vector<ValueId> args;
      for (const auto& p : info.parameters)
        args.push_back(emit_value(TirRead{places.at(p.symbol)}, p.type, source.span));
      const auto value = emit_value(TirCall{info.id, std::move(args)}, info.return_type, source.span);
      if (info.return_type != tir.types.void_type()) {
        const auto symbol = semantics.contract_results.at(info.id);
        const auto slot = local_place({symbol, info.return_type, {}, source.span});
        places.emplace(symbol, slot);
        assign_place(slot, value, source.span);
      }
      for (const auto& attr : source.attributes) if (attr.name == "ensures") {
        const auto condition = expression(attr.arguments.front());
        emit_value(TirBuiltinCall{BuiltinId::Assert, {condition}}, tir.types.void_type(), attr.span);
      }
      return_value(emit_value(TirBool{true}, tir.types.boolean(), source.span), source.span);
      current.reset();
    } else statements(source.body);
    if (scopes.size() != 1)
      throw DiagnosticError(DiagnosticKind::Internal, "unbalanced cleanup scopes after TIR lowering", source.span);
    if (current) {
      if (function.return_type != tir.types.void_type())
        throw DiagnosticError(DiagnosticKind::Internal,
                              "non-None function falls through in TIR lowering",
                              source.span);
      return_value({}, source.span);
    }
    tir.functions.push_back(std::move(function));
  }
  return tir;
}

} // namespace taipan
