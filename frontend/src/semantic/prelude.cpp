#include "taipan/semantic/prelude.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/semantic.hpp"
#include "taipan/support/diagnostic.hpp"
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"

namespace taipan {
namespace prelude {
const std::vector<AstProto>& protocols() {
    static const Ast declarations = Parser(Lexer(
#include "sequence.inc"
    ).lex()).parse();
    return declarations.protocols();
}

const Vector& vector() {
    // Check the ordinary generic implementation once. A distinct nominal
    // element lets lowering substitute T without confusing it with an index.
    static const auto library = [] {
        ModuleOptions options;
        options.resolver = [](const ModuleRequest& request) -> ModuleSource {
            if (request.module != "implementation")
                throw DiagnosticError(DiagnosticKind::Internal, "unexpected vector dependency", request.span);
            return {"std/vec.tp",
#include "vec.inc"
            };
        };
        auto module = analyze_source(R"(from implementation import Vec
struct Element:
    byte: u8
def layout(v: Vec[Element]) -> None:
    return
)", {}, options);
        const auto& structures = module.semantics.structures;
        const auto element = structures.at(0).type;
        const auto methods = structures.at(1).methods;
        const auto& fields = structures.at(1).fields;
        if (fields.size() != 1 || !module.semantics.types.is_element_storage(fields.front().type)
            || module.semantics.types.get(fields.front().type).parameters.front() != element)
            throw DiagnosticError(DiagnosticKind::Internal, "std.vec requires one Storage[T] field", {});
        return Vector{std::move(module), element, methods};
    }();
    return library;
}

bool Vector::writes(AstFunctionId method) const {
    return module.semantics.functions.at(method.value).parameters.front().access == AccessMode::InOut;
}
}

FunctionSymbol Semantic::vector_method(TypeId owner, const std::string& name, Span span) {
    const auto& library = prelude::vector();
    const auto method = library.methods.find(name);
    if (method == library.methods.end())
        throw DiagnosticError(DiagnosticKind::Semantic, "unknown Vec method: " + name, span);
    const auto& signature = library.module.semantics.functions.at(method->second.value);
    const auto& source = library.module.semantics.types;
    const auto element = model_.types.get(owner).parameters.front();
    auto substitute = [&](TypeId type) {
        if (type == library.element) return element;
        if (type == source.i64()) return model_.types.i64();
        if (type == source.void_type()) return model_.types.void_type();
        if (source.get(type).kind == TypeKind::Slice) return model_.types.slice_type(element);
        throw DiagnosticError(DiagnosticKind::Internal, "unsupported std.vec method signature", span);
    };
    FunctionSymbol result{method->second, {owner}, substitute(signature.return_type)};
    for (std::size_t i = 1; i < signature.parameters.size(); ++i)
        result.parameters.push_back(substitute(signature.parameters[i].type));
    return result;
}

bool Semantic::follows(TypeId type, const std::string& protocol) const {
    if (!generics_ || !generics_->standard_protocol(protocol)) return false;
    for (const auto& item : model_.conformances) if (item.type == type) {
        const auto& name = ast_.protocol(AstProtoId{item.proto.value}).name;
        if (name == protocol || name.starts_with(protocol + "[")) return true;
    }
    return false;
}

const FunctionSymbol& Semantic::sequence_method(TypeId type, const std::string& method) const {
    const auto id = model_.structures.at(struct_types_.at(type).value).methods.at(method);
    return functions_.at(function_name(ast_.function(id)));
}

// Reuse normal call checking, access inference and receiver write-back.
AstExprId GenericContext::sequence_call(AstExprId id, AstExprId receiver, std::string method,
                                   std::vector<AstExprId> args, std::optional<AstStmtId> assignment) {
    const auto span = ast_.expr(id).span;
    // Only restart if appending the member invalidates references held by
    // enclosing expressions. Restarting for every subscript is quadratic.
    const bool relocating = ast_.expressions().size() == ast_.expressions().capacity();
    const auto callee = ast_.add_expr({AstMemberExpr{receiver, std::move(method)}, span});
    rewrite(id, AstCallExpr{callee, std::move(args)});
    if (assignment) ast_.edit_stmt(*assignment).kind = AstExprStmt{id};
    if (relocating) throw GenericRestart{};
    return id;
}
}
