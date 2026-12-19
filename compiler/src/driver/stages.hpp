#pragma once

#include "backend/llvm/incremental.hpp"
#include "taipan/frontend.hpp"
#include "analysis/dependencies.hpp"

namespace taipan {
class StageCache {
public:
    StageCache(IncrementalCodegen& stats, bool enabled, bool freestanding);
    void configure(ModuleOptions& modules, BodyReplay& replay);
    Tir lower(const FrontendResult& frontend);
    Analysis analyze(const Tir& tir, AnalysisOptions options);
    MemoryPlan plan(const Tir& tir, const Analysis& analysis);

private:
    struct Body {
        std::string key;
        std::uint32_t symbol_base{};
        std::vector<AstExprId> expressions;
        std::vector<AstStmtId> variables, assignments;
        std::optional<TirFunction> tir;
    };
    struct PendingGroup {
        std::string key;
        OwnershipGroup group;
    };
    std::vector<std::optional<OwnershipSnapshot>> entries_;
    std::vector<PendingGroup> pending_;
    std::vector<std::uint8_t> inferred_;
    std::vector<std::string> contracts_;
    void publish(const Analysis&, const MemoryPlan&);
    incremental::Cache store_;
    IncrementalCodegen& stats_;
    std::string environment_;
    std::vector<Body> bodies_;

    Ast parse(std::string_view source);
    bool replay(const Ast&, const FunctionInfo&, const FunctionTable&, SemanticModel&, std::uint32_t&);
    void save(const std::string& key, const std::string& data);
};
}
