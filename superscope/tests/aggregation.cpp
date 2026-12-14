#include <cassert>
#include <cmath>
#include <optional>
#include <vector>

#include "protocols/aggregation.h"

using namespace ss;

// a worker must send its merged tile to the parent's advertised tile_port,
// not to a port derived from the parent's node id
int main() {
    std::optional<Endpoint> sent_to;
    Aggregator              agg(3, [&](const Endpoint& dst, const Tile&) { sent_to = dst; },
                                nullptr);

    // leader 9 is the root; its tile listener sits on a port chosen at runtime
    std::vector<NodeInfo> members = {
        {.id = 9, .tcp = {"127.0.0.1", 40001}, .hb = {"127.0.0.1", 40002}, .tile_port = 45678},
        {.id = 3, .tcp = {"127.0.0.1", 40003}, .hb = {"127.0.0.1", 40004}, .tile_port = 45679},
    };
    agg.update_topology(members, 9);

    Tile local = {
        .id     = 3,
        .seq    = 1,
        .hops   = 1,
        .w      = 1,
        .h      = 1,
        .pixels = {1.0f},
    };
    agg.submit_local(local);

    assert(sent_to.has_value());
    assert(sent_to->ip == "127.0.0.1");
    assert(sent_to->port == 45678);

    // recursive 512x512 split: 2 children split, 1 child keeps parent's rect
    std::vector<NodeInfo> m5;
    for (NodeId id = 1; id <= 5; ++id)
        m5.push_back({.id        = id,
                      .tcp       = {"127.0.0.1", static_cast<uint16_t>(40000 + id)},
                      .hb        = {"127.0.0.1", static_cast<uint16_t>(41000 + id)},
                      .tile_port = static_cast<uint16_t>(45000 + id)});
    auto rect_of = [&](NodeId id, const std::vector<NodeInfo>& m) {
        BinaryTreeTopology bt(id);
        bt.set_tree(m);
        return bt.tile_rect(512, 512);
    };
    auto r0 = rect_of(1, m5), r1 = rect_of(2, m5), r2 = rect_of(3, m5),
         r3 = rect_of(4, m5), r4 = rect_of(5, m5);
    assert(r0.w == 512 && r0.h == 512 && r1.w == 256 && r1.h == 512 && r2.x == 256);
    assert(r3.w == 256 && r3.h == 256 && r4.y == 256);
    std::vector<NodeInfo> m4(m5.begin(), m5.begin() + 4);
    auto                  r3_single = rect_of(4, m4);
    assert(r3_single.w == 256 && r3_single.h == 512);

    // pre-multiplied (r*w, g*w, b*w, w) sub-rect merge
    Tile parent{.id     = 1,
                .seq    = 1,
                .hops   = 2,
                .x      = 0,
                .y      = 0,
                .w      = 2,
                .h      = 1,
                .pixels = {0.4f, 0.4f, 0.4f, 2.0f, 0.4f, 0.4f, 0.4f, 2.0f}};
    Tile left{.id     = 2,
              .seq    = 1,
              .hops   = 8,
              .x      = 0,
              .y      = 0,
              .w      = 1,
              .h      = 1,
              .pixels = {8.0f, 8.0f, 8.0f, 8.0f}};
    Aggregator::fold_left(parent, left);
    assert(std::fabs(parent.pixels[0] / parent.pixels[3] - 0.84f) < 1e-4f);  // (0.2*2 + 1.0*8) / 10
    assert(std::fabs(parent.pixels[3] - 10.0f) < 1e-4f);
    assert(std::fabs(parent.pixels[4] / parent.pixels[7] - 0.2f) < 1e-4f);   // untouched right pixel
    assert(std::fabs(parent.pixels[7] - 2.0f) < 1e-4f);
    return 0;
}
