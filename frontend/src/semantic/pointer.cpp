#include "taipan/semantic/semantic.hpp"
#include <functional>

namespace taipan {
void Semantic::pointer_access() {
    struct Origin { SymbolId symbol; bool storage; std::size_t depth{}; auto operator<=>(const Origin&) const = default; };
    struct Path { std::size_t parameter, depth{}; auto operator<=>(const Path&) const = default; };
    struct Stored { Path target, source; auto operator<=>(const Stored&) const = default; };
    using Origins = std::set<Origin>;
    std::vector<std::set<Path>> returns(model_.functions.size()), writes(model_.functions.size());
    std::vector<std::set<Stored>> stores(model_.functions.size());
    for (auto& function : model_.functions) if (ast_.function(function.id).foreign) {
        for (std::size_t i = 0; i < function.parameters.size(); ++i) {
            auto& parameter = function.parameters[i];
            if (model_.types.get(parameter.type).kind != TypeKind::Pointer) continue;
            const auto contract = function.foreign_contracts.at(i);
            parameter.access = contract.access == ForeignAccess::Read ? AccessMode::Let : AccessMode::InOut;
            auto current = parameter.type;
            for (std::size_t depth = 0; model_.types.get(current).kind == TypeKind::Pointer; ++depth) {
                if (contract.access != ForeignAccess::Read) writes[function.id.value].insert({i, depth});
                if (!contract.noescape && model_.types.get(function.return_type).kind == TypeKind::Pointer) returns[function.id.value].insert({i, depth});
                const auto target = model_.types.get(current).parameters.front();
                if (contract.access != ForeignAccess::Read && model_.types.get(target).kind == TypeKind::Pointer)
                    for (std::size_t j = 0; j < function.parameters.size(); ++j) {
                        auto source = function.parameters[j].type;
                        for (std::size_t source_depth = 0; model_.types.get(source).kind == TypeKind::Pointer; ++source_depth) {
                            if (source == target && !function.foreign_contracts.at(j).noescape) stores[function.id.value].insert(Stored{{i, depth}, {j, source_depth}});
                            source = model_.types.get(source).parameters.front();
                        }
                    }
                current = target;
            }
        }
    }
    bool changed;
    do {
        changed = false;
        for (auto& function : model_.functions) {
            if (ast_.function(function.id).foreign) continue;
            std::map<SymbolId, Origins> bindings;
            for (const auto& parameter : function.parameters)
                if (model_.types.get(parameter.type).kind == TypeKind::Pointer || model_.types.is_resource(parameter.type))
                    bindings[parameter.symbol].insert({parameter.symbol, false});
            auto write = [&](const Origins& origins) {
                for (std::size_t i = 0; i < function.parameters.size(); ++i) {
                    auto& parameter = function.parameters[i];
                    const auto& signature = functions_.at(function_name(ast_.function(function.id)));
                    for (const auto& origin : origins) if (origin.symbol == parameter.symbol && !origin.storage) {
                        changed |= writes[function.id.value].insert({i, origin.depth}).second;
                        if (parameter.access != AccessMode::InOut) { parameter.access = AccessMode::InOut; changed = true; }
                    }
                    if (signature.receiver && origins.contains({parameter.symbol, true}) && parameter.symbol == function.parameters.front().symbol && !function.mutates_receiver) {
                        function.mutates_receiver = true; changed = true;
                    }
                }
            };
            auto follow = [&](Origins origins, std::size_t depth) {
                for (std::size_t i = 0; i < depth; ++i) {
                    Origins next;
                    for (const auto& origin : origins) {
                        if (origin.storage) next.insert(bindings[origin.symbol].begin(), bindings[origin.symbol].end());
                        else next.insert({origin.symbol, false, origin.depth + 1});
                    }
                    origins = std::move(next);
                }
                return origins;
            };
            auto stored = [&](const Origins& targets, const Origins& values) {
                for (const auto& target : targets) {
                    if (target.storage) bindings[target.symbol].insert(values.begin(), values.end());
                    else for (const auto& value : values) if (!value.storage)
                        for (std::size_t i = 0; i < function.parameters.size(); ++i) for (std::size_t j = 0; j < function.parameters.size(); ++j)
                            if (function.parameters[i].symbol == target.symbol && function.parameters[j].symbol == value.symbol)
                                changed |= stores[function.id.value].insert(Stored{{i, target.depth}, {j, value.depth}}).second;
                }
            };
            std::function<Origins(AstExprId)> expression = [&](AstExprId id) -> Origins {
                const auto& kind = ast_.expr(id).kind;
                if (std::holds_alternative<AstAddressExpr>(kind)) return {{model_.addresses.at(id).root, true}};
                if (const auto* name = std::get_if<AstNameExpr>(&kind)) {
                    (void)name;
                    const auto found = model_.expressions.find(id);
                    if (found != model_.expressions.end() && found->second.symbol) return bindings[*found->second.symbol];
                } else if (const auto* load = std::get_if<AstDereferenceExpr>(&kind)) {
                    auto origins = expression(load->operand);
                    if (model_.types.get(model_.expressions.at(id).type).kind == TypeKind::Pointer) {
                        return follow(origins, 1);
                    }
                } else if (const auto* call = std::get_if<AstCallExpr>(&kind)) {
                    const auto& callee = model_.expressions.at(call->callee);
                    std::vector<Origins> arguments;
                    if (callee.receiver_call) arguments.push_back(expression(std::get<AstMemberExpr>(ast_.expr(call->callee).kind).object));
                    for (const auto argument : call->arguments) arguments.push_back(expression(argument));
                    if (callee.builtin == BuiltinId::PtrOffset) return arguments.at(0);
                    Origins result;
                    if (callee.builtin == BuiltinId::MemCopy || callee.builtin == BuiltinId::MemFill)
                        write(arguments.at(0));
                    if (callee.function) {
                        auto argument = [&](Path path) { return follow(arguments[path.parameter], path.depth); };
                        for (const auto& path : writes[callee.function->value]) write(argument(path));
                        for (const auto& path : returns[callee.function->value]) {
                            const auto origins = argument(path);
                            result.insert(origins.begin(), origins.end());
                        }
                        for (const auto& edge : stores[callee.function->value]) stored(argument(edge.target), argument(edge.source));
                    }
                    return result;
                } else if (const auto* binary = std::get_if<AstBinaryExpr>(&kind)) { (void)expression(binary->lhs); (void)expression(binary->rhs); }
                else if (const auto* member = std::get_if<AstMemberExpr>(&kind)) {
                    auto origins = expression(member->object);
                    const auto object = model_.expressions.find(member->object);
                    if (object != model_.expressions.end() && model_.types.is_resource(object->second.type)) return origins;
                }
                else if (const auto* index = std::get_if<AstIndexExpr>(&kind)) { (void)expression(index->object); (void)expression(index->index); }
                else if (const auto* array = std::get_if<AstArrayExpr>(&kind)) { for (const auto element : array->elements) (void)expression(element); }
                else if (const auto* slice = std::get_if<AstSliceExpr>(&kind)) {
                    (void)expression(slice->object);
                    for (const auto item : {slice->start, slice->stop, slice->step}) if (item) (void)expression(*item);
                } else std::visit([&](const auto& value) { if constexpr (requires { value.operand; }) (void)expression(value.operand); }, kind);
                return {};
            };
            std::function<void(const std::vector<AstStmtId>&)> body = [&](const auto& source) {
                for (const auto id : source) std::visit([&](const auto& node) {
                    using T = std::decay_t<decltype(node)>;
                    if constexpr (std::is_same_v<T, AstVariableStmt> || std::is_same_v<T, AstAssignStmt>) {
                        const auto origins = expression([&] { if constexpr (std::is_same_v<T, AstVariableStmt>) return node.initializer; else return node.value; }());
                        const auto symbol = [&] { if constexpr (std::is_same_v<T, AstVariableStmt>) return model_.variables.at(id).symbol; else return model_.assignments.at(id).symbol; }();
                        bindings[symbol].insert(origins.begin(), origins.end());
                    } else if constexpr (std::is_same_v<T, AstPointerAssignStmt>) {
                        const auto targets = expression(node.pointer);
                        const auto values = expression(node.value);
                        write(targets);
                        stored(targets, values);
                    } else if constexpr (std::is_same_v<T, AstReturnStmt>) {
                        if (node.value) {
                            const auto origins = expression(*node.value);
                            for (std::size_t i = 0; i < function.parameters.size(); ++i)
                                for (const auto& origin : origins) if (origin.symbol == function.parameters[i].symbol && !origin.storage)
                                    changed |= returns[function.id.value].insert({i, origin.depth}).second;
                        }
                    } else if constexpr (std::is_same_v<T, AstFieldAssignStmt>) { (void)expression(node.target); (void)expression(node.value); }
                    else if constexpr (std::is_same_v<T, AstExprStmt>) (void)expression(node.value);
                    else if constexpr (std::is_same_v<T, AstIfStmt>) { (void)expression(node.condition); body(node.yes); body(node.no); }
                    else if constexpr (std::is_same_v<T, AstWhileStmt>) { (void)expression(node.condition); body(node.body); body(node.otherwise); }
                    else if constexpr (std::is_same_v<T, AstForStmt>) {
                        if (model_.array_iterations.contains(node.iterable)) (void)expression(node.iterable);
                        else for (const auto arg : model_.ranges.at(node.iterable).arguments) (void)expression(arg);
                        body(node.body); body(node.otherwise);
                    }
                    else if constexpr (std::is_same_v<T, AstUnsafeStmt>) body(node.body);
                    else if constexpr (std::is_same_v<T, AstWithStmt>) { (void)expression(node.context); body(node.body); }
                    else if constexpr (std::is_same_v<T, AstMatchStmt>) { (void)expression(node.value); for (const auto& arm : node.arms) body(arm.body); }
                }, ast_.stmt(id).kind);
            };
            for (;;) {
                const auto before = bindings;
                body(ast_.function(function.id).body);
                if (before == bindings) break;
            }
        }
    } while (changed);
}
}
