#include "stitcher.h"
#include <algorithm>
#include <cstdio>

namespace ss {

std::vector<uint8_t> Stitcher::to_buffer(const Tile& t) {
    char hdr[64];
    int hlen = std::snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", t.w, t.h);
    std::vector<uint8_t> out;
    out.reserve((size_t)hlen + t.pixels.size() * 3);
    out.insert(out.end(), (uint8_t*)hdr, (uint8_t*)hdr + hlen);
    for (float p : t.pixels) {
        uint8_t v = (uint8_t)(std::max(0.f, std::min(1.f, p)) * 255.f);
        out.push_back(v); out.push_back(v); out.push_back(v);
    }
    return out;
}

} // namespace ss
