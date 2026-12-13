#pragma once

#include <array>
#include "module.hpp"
#include "taipan/semantic/symbols.hpp"

namespace taipan::statistics {
inline constexpr std::string_view module = "std.statistics";

struct Function {
    ModuleExport member;
    BuiltinId builtin;
};

inline constexpr Function functions[]{
    {{"mean", "std.statistics::mean"}, BuiltinId::StatsMean},
    {{"median", "std.statistics::median"}, BuiltinId::StatsMedian},
    {{"variance", "std.statistics::variance"}, BuiltinId::StatsVariance},
    {{"pvariance", "std.statistics::pvariance"}, BuiltinId::StatsPvariance},
    {{"stdev", "std.statistics::stdev"}, BuiltinId::StatsStdev},
    {{"pstdev", "std.statistics::pstdev"}, BuiltinId::StatsPstdev},
};

inline constexpr auto exports = [] {
    std::array<ModuleExport, std::size(functions)> result{};
    for (std::size_t i = 0; i < result.size(); ++i) result[i] = functions[i].member;
    return result;
}();
}
