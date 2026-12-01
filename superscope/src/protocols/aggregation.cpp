#include "protocols/aggregation.h"
#include <arpa/inet.h>
#include <cstring>
#include "network/messages.h"

namespace ss {

std::vector<uint8_t> encode_tile(const Tile& t) {
    TileHeader h = {
        .tile_id     = htonl(t.id),
        .seq_num     = 0,
        .stage_hops  = htonl(t.hops),
        .width       = htonl(t.w),
        .height      = htonl(t.h),
        .pixel_count = htonl((uint32_t)t.pixels.size()),
    };
    uint32_t seq_hi = htonl((uint32_t)(t.seq >> 32));
    uint32_t seq_lo = htonl((uint32_t)(t.seq & 0xFFFFFFFF));
    std::memcpy(&h.seq_num, &seq_hi, 4);
    std::memcpy((uint8_t*)&h.seq_num + 4, &seq_lo, 4);

    std::vector<uint8_t> out(sizeof(h) + t.pixels.size() * sizeof(float));
    std::memcpy(out.data(), &h, sizeof(h));
    std::memcpy(out.data() + sizeof(h), t.pixels.data(), t.pixels.size() * sizeof(float));
    return out;
}

bool decode_tile(const uint8_t* data, size_t len, Tile& out) {
    if (len < sizeof(TileHeader)) return false;
    TileHeader h{};
    std::memcpy(&h, data, sizeof(h));
    out.id      = ntohl(h.tile_id);
    out.hops    = ntohl(h.stage_hops);
    out.w       = ntohl(h.width);
    out.h       = ntohl(h.height);
    uint32_t pc = ntohl(h.pixel_count);
    uint32_t hi, lo;
    std::memcpy(&hi, &h.seq_num, 4);
    std::memcpy(&lo, (uint8_t*)&h.seq_num + 4, 4);
    out.seq = ((uint64_t)ntohl(hi) << 32) | ntohl(lo);
    if (len < sizeof(h) + pc * sizeof(float)) return false;
    out.pixels.resize(pc);
    std::memcpy(out.pixels.data(), data + sizeof(h), pc * sizeof(float));
    return true;
}

Aggregator::Aggregator(NodeId local_id, SendTileFn send_fn, OnResultReady on_ready, )
    : m_local_id(local_id),
      m_send(std::move(send_fn)),
      m_on_ready(std::move(on_ready)),
      m_topo(m_local_id) {}

void Aggregator::submit_local(const Tile& tile) {
    std::local_guard<std::mutex> lk(m_mtx);
    m_epochs[tile.seq].local = tile;
    try_flush(tile.seq);
}

void Aggregator::on_remote_tile(NodeId from, const Tile& tile) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_epochs[tile.seq].remote[from] = tile;
    try_flush(tile.seq);
}

void Aggregator::update_topology(const std::vector<NodeInfo>& members, NodeId leader_id) {
    if (!members.empty() && members.front().id == leader_id) {
        m_topo.set_tree(members);
    } else {
        m_topo.set_root(leader_id);
        m_topo.set_members(members);
    }
}

void Aggregator::try_flush(SeqNum seq) {
    // check if seq num is valid
    auto it = m_epochs.find(seq);
    if (it == m_epochs.end() || !it->second.local.has_value()) return;

    auto children = m_topo.children();

    // check if has received all result from children
    for (const auto& child : children) {
        if (!it->second.received.count(child.id)) return;
        // TODO: what if a child die here, this will never get reduced
        // ie. a single child can hold up the entire path up to root?
    }

    // merge and remove epoch once completed
    Tile merged = *it->second.local;
    if (merged.hops == 0) merged.hops = 1;
    for (const auto& child : children) {
        merged = reduce_tiles(merged, it->second.received.at(child.id));
    }
    merged.id = m_local_id;
    m_epochs.erase(it);

    // send to parent and call ready callback
    auto parent = m_topo.parent();
    if (parent.has_value() && m_send)
        m_send(tile_endpoint(*parent), merged);
    else if (m_on_ready)
        m_on_ready(merged);
}

static Tile Aggregator::reduce_tiles(const Tile& a, const Tile& b) {
    uint32_t wa    = a.hops > 0 ? a.hops : 1;
    uint32_t wb    = b.hops > 0 ? b.hops : 1;
    float    denom = (float)(wa + wb);

    Tile out = {
        .id     = a.id,
        .seq    = a.seq,
        .hops   = wa + wb,
        .w      = a.w,
        .h      = a.h,
        .pixels = std::vector<float>(a.pixels.size(), 0.0f),
    };
    size_t n = std::min(a.pixels.size(), b.pixels.size());
    for (size_t i = 0; i < n; ++i) {
        out.pixels[i] = (a.pixels[i] * wa + b.pixels[i] * wb) / denom;
    }
    return out;
}

static Endpoint Aggregator::tile_endpoint(const NodeInfo& info) {
    uint16_t port = (node.tcp.ip == "127.0.0.1")
        ? (uint16_t)(kTilePortBase + node.id)
        : kTilePortBase;
    return {.ip = node.tcp.ip, .port = port};
}

}  // namespace ss
