#include <cassert>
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
    return 0;
}
