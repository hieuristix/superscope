#pragma once
#include "protocols/aggregation.h"
#include <vector>

namespace ss {

// utility for encoding tiles into ppm output images
struct Stitcher {
    // encode a tile as a binary ppm (p6) byte buffer for tcp transfer
    static std::vector<uint8_t> to_buffer(const Tile& t);
};

} // namespace ss
