#include "taipan/frontend.hpp"

#include <utility>
#include "taipan/syntax/lexer.hpp"
#include "taipan/syntax/parser.hpp"
#include "taipan/semantic/semantic.hpp"
#include "taipan/semantic/generic.hpp"
#include "taipan/semantic/comptime.hpp"

namespace taipan {

FrontendResult analyze_source(std::string_view source, const ForeignResolver& resolver, const ModuleOptions& modules,
                              const BodyReplay& replay) {
    SourceMap sources;
    try {
        auto ast = resolve_modules(source, resolver, modules, sources);
        prepare_comptime(ast);
        GenericContext generics(ast);
        for (;;) {
            try {
                auto semantics = Semantic(ast, &generics).analyze(replay);
                return {std::move(ast), std::move(semantics), std::move(sources)};
            } catch (const GenericRestart&) {}
        }
    } catch (DiagnosticError& error) { sources.annotate(error); throw; }
}

}
