#pragma once
#include <string>
#include <string_view>
#include <vector>
#include "taipan/support/span.hpp"
#include "taipan/foreign.hpp"
#include "taipan/modules.hpp"

namespace taipan {
struct LintDiagnostic { std::string code; std::string message; Span span; std::optional<SourceLocation> location{}; };
struct TestInfo { std::string name; Span span; };
[[nodiscard]] std::string format_source(std::string_view source);
[[nodiscard]] std::vector<LintDiagnostic> lint_source(std::string_view source, const ForeignResolver& resolver = {}, const ModuleOptions& modules = {});
[[nodiscard]] std::vector<TestInfo> discover_tests(std::string_view source, const ForeignResolver& resolver = {}, const ModuleOptions& modules = {});
}
