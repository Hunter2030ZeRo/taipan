#pragma once

#include "backend/llvm/incremental.hpp"
#include "taipan/frontend.hpp"

namespace taipan {
class StageCache {
public:
    StageCache(IncrementalCodegen& stats, bool enabled, bool freestanding);
    void configure(ModuleOptions& modules, BodyReplay& replay);
    Tir lower(const FrontendResult& frontend);
    MemoryPlan plan(const Tir& tir, const Analysis& analysis);

private:
    struct Body {
        std::string key;
        std::uint32_t symbol_base{};
        std::vector<AstExprId> expressions;
        std::vector<AstStmtId> variables, assignments;
        std::optional<TirFunction> tir;
    };
    incremental::Cache store_;
    IncrementalCodegen& stats_;
    std::string environment_;
    std::vector<Body> bodies_;

    Ast parse(std::string_view source);
    bool replay(const Ast&, const FunctionInfo&, const FunctionTable&, SemanticModel&, std::uint32_t&);
    void save(const std::string& key, const std::string& data);
};
}
