#pragma once

#include "ir/tir.hpp"
#include <type_traits>

namespace taipan::analysis_detail {
// Enumerate all direct operands. A new TIR operation must describe its uses.
template<class Value, class Place>
bool reads(const TirValueKind& kind, Value use, Place read) {
    const auto all = [&](const auto& arguments) {
        for (const auto arg : arguments) if (!use(arg)) return false;
        return true;
    };
    return std::visit([&]<class T>(const T& v) {
        if constexpr (std::is_same_v<T, TirRead> || std::is_same_v<T, TirAddress>) return read(v.place);
        else if constexpr (std::is_same_v<T, TirBinary>) return use(v.lhs) && use(v.rhs);
        else if constexpr (std::is_same_v<T, TirNegate> || std::is_same_v<T, TirBitNot>) return use(v.operand);
        else if constexpr (std::is_same_v<T, TirLoad>) return use(v.pointer);
        else if constexpr (std::is_same_v<T, TirExecutorCreate>) return !v.workers || use(*v.workers);
        else if constexpr (std::is_same_v<T, TirTaskCreate>) return all(v.arguments) && use(v.executor);
        else if constexpr (std::is_same_v<T, TirTaskJoin>) return use(v.task) && read(v.handle);
        else if constexpr (std::is_same_v<T, TirCall> || std::is_same_v<T, TirBuiltinCall>
            || std::is_same_v<T, TirConstruct> || std::is_same_v<T, TirEnumConstruct>) return all(v.arguments);
        else if constexpr (std::is_same_v<T, TirArray>) return all(v.elements);
        else if constexpr (std::is_same_v<T, TirField> || std::is_same_v<T, TirTag>
            || std::is_same_v<T, TirEnumField>) return use(v.object);
        else if constexpr (std::is_same_v<T, TirUpdateField>) return use(v.object) && use(v.value);
        else if constexpr (std::is_same_v<T, TirReceiver>) return use(v.call);
        else if constexpr (std::is_same_v<T, TirArrayIndex> || std::is_same_v<T, TirSliceIndex>)
            return use(v.object) && use(v.index);
        else if constexpr (std::is_same_v<T, TirArrayUpdate>) return use(v.object) && use(v.index) && use(v.value);
        else if constexpr (std::is_same_v<T, TirSlice>)
            return use(v.object) && all(v.indices) && (!v.start || use(*v.start)) && (!v.stop || use(*v.stop)) && (!v.step || use(*v.step));
        else {
            static_assert(std::is_same_v<T, TirInteger> || std::is_same_v<T, TirChar>
                || std::is_same_v<T, TirStringLiteral> || std::is_same_v<T, TirFloat>
                || std::is_same_v<T, TirBool> || std::is_same_v<T, TirNone>, "unhandled TIR value kind");
            return true;
        }
    }, kind);
}
}
