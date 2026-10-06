#include "ir/tir.hpp"

#include "taipan/support/diagnostic.hpp"
#include <functional>
#include <map>
#include <deque>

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
    throw DiagnosticError(DiagnosticKind::Internal, "unsupported cyclic TIR CFG", {});
  }
  return flow;
}

Tir lower_tir(const Ast &ast, const SemanticModel &semantics) {
  Tir tir{semantics.types, {}};
  for (const auto &info : semantics.functions) {
    const auto &source = ast.function(info.id);
    TirFunction function;
    function.id = info.id;
    function.name = source.name;
    function.return_type = info.return_type;
    function.entry = BlockId{0};
    function.no_alloc = info.no_alloc;
    function.inline_hint = info.inline_hint;
    function.blocks.push_back({BlockId{0}, {}, TirReturn{}});
    std::optional<BlockId> current = function.entry;
    auto new_block = [&] {
      const BlockId id{static_cast<std::uint32_t>(function.blocks.size())};
      function.blocks.push_back({id, {}, TirReturn{}});
      return id;
    };
    std::map<SymbolId, PlaceId> places;
    for (std::size_t i = 0; i < info.parameters.size(); ++i) {
      const auto &parameter = info.parameters[i];
      places.emplace(parameter.symbol, PlaceId{static_cast<std::uint32_t>(
                                           function.places.size())});
      function.places.push_back(
          {parameter.symbol, parameter.type, i, source.parameters.at(i).span});
      function.parameters.push_back(parameter.type);
    }
    std::function<ValueId(AstExprId)> expression = [&](AstExprId id) {
      const auto &expr = ast.expr(id);
      const auto &resolved = semantics.expressions.at(id);
      TirValueKind kind;
      if (const auto *value = std::get_if<AstIntegerExpr>(&expr.kind))
        kind = TirInteger{value->value};
      else if (const auto *value = std::get_if<AstStringExpr>(&expr.kind))
        kind = TirStringLiteral{value->value};
      else if (const auto *value = std::get_if<AstBoolExpr>(&expr.kind))
        kind = TirBool{value->value};
      else if (std::holds_alternative<AstNameExpr>(expr.kind) &&
               resolved.symbol)
        kind = TirRead{places.at(*resolved.symbol)};
      else if (const auto *value = std::get_if<AstBinaryExpr>(&expr.kind)) {
        const auto lhs = expression(value->lhs);
        const auto rhs = expression(value->rhs);
        kind = TirBinary{value->op, lhs, rhs};
      } else if (const auto *value = std::get_if<AstCallExpr>(&expr.kind)) {
        const auto &callee = semantics.expressions.at(value->callee);
        std::vector<ValueId> arguments;
        for (const auto argument : value->arguments)
          arguments.push_back(expression(argument));
        if (callee.builtin)
          kind = TirBuiltinCall{*callee.builtin, std::move(arguments)};
        else
          kind = TirCall{callee.function.value(), std::move(arguments)};
      } else {
        throw DiagnosticError(DiagnosticKind::Internal,
                              "function value used outside direct call",
                              expr.span);
      }
      const ValueId result{static_cast<std::uint32_t>(function.values.size())};
      function.values.push_back({std::move(kind), resolved.type, expr.span});
      function.blocks.at(current->value).instructions.push_back(result);
      return result;
    };
    std::function<void(const std::vector<AstStmtId>&)> statements = [&](const auto& body) {
      for (const auto id : body) {
        const auto &stmt = ast.stmt(id);
        if (const auto *variable = std::get_if<AstVariableStmt>(&stmt.kind)) {
          const auto &local = semantics.variables.at(id);
          const auto value = expression(variable->initializer);
          const PlaceId place{static_cast<std::uint32_t>(function.places.size())};
          function.places.push_back({local.symbol, local.type, {}, stmt.span});
          places.emplace(local.symbol, place);
          function.blocks.at(current->value).instructions.push_back(TirAssign{place, value});
        } else if (const auto *expr = std::get_if<AstExprStmt>(&stmt.kind)) {
          (void)expression(expr->value);
        } else if (const auto* branch = std::get_if<AstIfStmt>(&stmt.kind)) {
          const auto condition = expression(branch->condition);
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
        } else {
          std::optional<ValueId> value;
          const auto &returned = std::get<AstReturnStmt>(stmt.kind);
          if (returned.value) value = expression(*returned.value);
          function.blocks.at(current->value).terminator = TirReturn{value};
          current.reset();
        }
      }
    };
    statements(source.body);
    if (current) {
      if (function.return_type != tir.types.void_type())
        throw DiagnosticError(DiagnosticKind::Internal,
                              "non-None function falls through in TIR lowering",
                              source.span);
      function.blocks.at(current->value).terminator = TirReturn{};
    }
    tir.functions.push_back(std::move(function));
  }
  return tir;
}

} // namespace taipan
