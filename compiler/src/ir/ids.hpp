#pragma once

#include "taipan/support/ids.hpp"

namespace taipan {

struct ValueTag;
struct PlaceTag;
struct BlockTag;

using ValueId = Id<ValueTag>;
using PlaceId = Id<PlaceTag>;
using BlockId = Id<BlockTag>;

}
