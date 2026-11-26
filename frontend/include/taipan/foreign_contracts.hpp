#pragma once

#include <compare>

namespace taipan {

// Unknown remains conservative. These facts describe borrowed pointee access,
// not allocation validity, initialization coverage or ownership consumption.
enum class ForeignAccess { Unknown, Read, Write, ReadWrite };
struct ForeignParameterContract {
    ForeignAccess access{ForeignAccess::Unknown};
    bool noescape{};
    auto operator<=>(const ForeignParameterContract&) const = default;
};

}
