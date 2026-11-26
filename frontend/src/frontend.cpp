#include "taipan/frontend.hpp"

#include <utility>
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/generic.hpp"

namespace taipan {

FrontendResult analyze_source(std::string_view source, const ForeignResolver& resolver, const ModuleOptions& modules) {
    SourceMap sources;
    try {
        auto ast = resolve_modules(source, resolver, modules, sources);
        GenericContext generics(ast);
        for (;;) {
            try {
                auto semantics = Semantic(ast, &generics).analyze();
                return {std::move(ast), std::move(semantics), std::move(sources)};
            } catch (const GenericRestart&) {}
        }
    } catch (DiagnosticError& error) { sources.annotate(error); throw; }
}

}
