#include "protocols/aggregation.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <cstring>
#include "logger.h"
#include "network/framing.h"
#include "network/messages.h"

namespace ss {

std::vector<uint8_t> encode_tile(const Tile& t) {
    TileHeader h{};
    h.tile_id     = htonl(t.id);
    h.seq_num     = hton64(t.seq);
    h.stage_hops  = htonl(t.hops);
    h.x           = htonl(t.x);
    h.y           = htonl(t.y);
    h.width       = htonl(t.w);
    h.height      = htonl(t.h);
    h.pixel_count = htonl((uint32_t)t.pixels.size());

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
    out.seq     = ntoh64(h.seq_num);
    out.hops    = ntohl(h.stage_hops);
    out.x       = ntohl(h.x);
    out.y       = ntohl(h.y);
    out.w       = ntohl(h.width);
    out.h       = ntohl(h.height);
    uint32_t pc = ntohl(h.pixel_count);
    if (len < sizeof(h) + pc * sizeof(float)) return false;
    out.pixels.resize(pc);
    std::memcpy(out.pixels.data(), data + sizeof(h), pc * sizeof(float));
    return true;
}

Aggregator::Aggregator(NodeId local_id, OnResultReady on_ready)
    : m_local_id(local_id),
      m_send([this](const Endpoint& dst, const Tile& t) { send_tile(dst, t); }),
      m_on_ready(std::move(on_ready)),
      m_topo(m_local_id) {}

Aggregator::Aggregator(NodeId local_id, SendTileFn send_fn, OnResultReady on_ready)
    : m_local_id(local_id),
      m_send(std::move(send_fn)),
      m_on_ready(std::move(on_ready)),
      m_topo(m_local_id) {}

Aggregator::~Aggregator() {
    stop();
}

void Aggregator::start(uint16_t tile_port) {
    m_srv     = Socket::tcp_server(tile_port);
    m_running = true;
    m_thr     = std::thread(&Aggregator::recv_loop, this);
}

void Aggregator::stop() {
    m_running = false;
    m_srv.close();
    if (m_thr.joinable()) m_thr.join();
}

void Aggregator::submit_local(const Tile& tile) {
    std::optional<FlushResult> res;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        auto&                       ep = m_epochs[tile.seq];
        if (!ep.pinned) {
            ep.pinned = true;
            for (const auto& c : m_topo.children()) ep.expected_children.push_back(c.id);
            int lvls    = std::max(1, m_topo.levels_below());
            ep.deadline = Clock::now() + std::chrono::milliseconds(lvls * 500);
        }
        ep.local = tile;
        res      = try_flush_locked(tile.seq);
    }
    dispatch_flush(res);
}

void Aggregator::on_remote_tile(NodeId from, const Tile& tile) {
    std::optional<FlushResult> res;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        auto&                       ep = m_epochs[tile.seq];
        if (!ep.pinned) {
            ep.pinned = true;
            for (const auto& c : m_topo.children()) ep.expected_children.push_back(c.id);
            int lvls    = std::max(1, m_topo.levels_below());
            ep.deadline = Clock::now() + std::chrono::milliseconds(lvls * 500);
        }
        ep.received[from] = tile;
        res               = try_flush_locked(tile.seq);
    }
    dispatch_flush(res);
}

void Aggregator::update_topology(const std::vector<NodeInfo>& members, NodeId leader_id) {
    if (!members.empty() && members.front().id == leader_id) {
        m_topo.set_tree(members);
    } else {
        m_topo.build(leader_id, members);
    }
}

TileRect Aggregator::local_rect(uint32_t full_w, uint32_t full_h) const {
    return m_topo.tile_rect(full_w, full_h);
}

std::optional<Aggregator::FlushResult> Aggregator::try_flush_locked(SeqNum seq, bool force) {
    auto it = m_epochs.find(seq);
    if (it == m_epochs.end() || !it->second.local.has_value()) return std::nullopt;

    if (!force) {
        for (NodeId cid : it->second.expected_children) {
            if (!it->second.received.count(cid)) return std::nullopt;
        }
    }

    Tile merged = std::move(*it->second.local);
    if (merged.hops == 0) merged.hops = 1;
    for (const auto& [_, child_tile] : it->second.received) {
        fold_left(merged, child_tile);
    }
    merged.id = m_local_id;
    m_epochs.erase(it);

    auto parent = m_topo.parent();
    if (parent.has_value()) {
        return FlushResult{.dst = tile_endpoint(*parent), .tile = std::move(merged)};
    }
    return FlushResult{.dst = std::nullopt, .tile = std::move(merged)};
}

void Aggregator::dispatch_flush(const std::optional<FlushResult>& res) {
    if (!res.has_value()) return;
    if (res->dst.has_value()) {
        if (m_send) m_send(*res->dst, res->tile);
    } else if (m_on_ready) {
        m_on_ready(res->tile);
    }
}

void Aggregator::recv_loop() {
    while (m_running) {
        pollfd pfd_srv{.fd = m_srv.fd(), .events = POLLIN, .revents = 0};
        int    ready = poll(&pfd_srv, 1, 50);
        if (!m_running) break;

        if (ready > 0 && (pfd_srv.revents & POLLIN)) {
            sockaddr_in pa{};
            socklen_t   pl  = sizeof(pa);
            int         pfd = accept(m_srv.fd(), (sockaddr*)&pa, &pl);
            if (pfd >= 0) {
                Socket::set_timeouts(pfd, 2000, 2000);
                std::vector<uint8_t> frm;
                bool                 ok = recv_framed(pfd, frm);
                ::close(pfd);
                if (ok) {
                    Tile t;
                    if (decode_tile(frm.data(), frm.size(), t)) {
                        SS_SERVER_INFO(m_local_id, "received tile from {} (seq={}, {}x{}@{},{})",
                                       t.id, t.seq, t.w, t.h, t.x, t.y);
                        on_remote_tile(t.id, t);
                    }
                }
            }
        }

        // Flush any epoch whose TAG deadline expired (parent already has its own noisy render)
        std::vector<FlushResult> expired;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            auto                        now = Clock::now();
            std::vector<SeqNum>         seqs;
            for (const auto& [seq, ep] : m_epochs) {
                if (ep.local.has_value() && now >= ep.deadline) seqs.push_back(seq);
            }
            for (SeqNum seq : seqs) {
                if (auto res = try_flush_locked(seq, /*force=*/true))
                    expired.push_back(std::move(*res));
            }
        }
        for (const auto& res : expired) dispatch_flush(res);
    }
}

void Aggregator::send_tile(const Endpoint& dst, const Tile& tile) {
    try {
        Socket c = Socket::tcp_client(dst.ip, dst.port);
        send_framed(c.fd(), encode_tile(tile));
    } catch (const std::exception& e) {
        SS_SERVER_ERROR(m_local_id, "send tile failed: {}", e.what());
    }
}

void Aggregator::fold_left(Tile& a, const Tile& b) {
    if (a.w == 0 || a.h == 0 || b.w == 0 || b.h == 0) return;
    if (b.x < a.x || b.y < a.y || b.x + b.w > a.x + a.w || b.y + b.h > a.y + a.h) return;
    size_t a_px = static_cast<size_t>(a.w) * a.h;
    size_t b_px = static_cast<size_t>(b.w) * b.h;
    if (a.pixels.size() != a_px * 4 || b.pixels.size() != b_px * 4) return;

    for (uint32_t row = 0; row < b.h; ++row) {
        for (uint32_t col = 0; col < b.w; ++col) {
            float*       pa = &a.pixels[((b.y - a.y + row) * a.w + (b.x - a.x + col)) * 4];
            const float* pb = &b.pixels[(row * b.w + col) * 4];
            for (int c = 0; c < 4; ++c) pa[c] += pb[c];
        }
    }
    a.hops += std::max(1u, b.hops);
}

Endpoint Aggregator::tile_endpoint(const NodeInfo& info) {
    return {.ip = info.tcp.ip, .port = info.tile_port};
}

}  // namespace ss
