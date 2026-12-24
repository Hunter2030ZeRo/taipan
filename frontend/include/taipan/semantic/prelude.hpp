#pragma once

#include "taipan/frontend.hpp"

namespace taipan::prelude {
const std::vector<AstProto>& protocols();
std::optional<std::string> sequence_field(const Ast& ast, const AstStruct& record);

// The IDs here belong to the isolated standard module, never the caller.
struct Vector {
    FrontendResult module;
    TypeId element;
    std::map<std::string, AstFunctionId> methods;
    bool writes(AstFunctionId method) const;
};
const Vector& vector();
}
