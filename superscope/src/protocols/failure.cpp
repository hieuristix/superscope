#include "protocols/failure.h"
#include "network/messages.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <cstring>
#include <utility>

namespace ss {

FailureDetector::FailureDetector(NodeId local_id, const Endpoint& bind_ep, OnNodeFailed on_fail)
    : m_local_id(local_id), m_bind_ep(bind_ep), m_on_fail(std::move(on_fail)) {
    HbPayload payload = {.sender_id = htonl(local_id)};
    m_hb_pkt          = build_packet(MsgType::Heartbeat, local_id, &payload, sizeof(payload));
}

FailureDetector::~FailureDetector() {
    stop();
}

void FailureDetector::start() {
    if (m_running) return;

    m_socket = Socket::udp_listener(m_bind_ep.port);

    m_running = true;

    try {
        m_thread = std::thread(&FailureDetector::monitor_loop, this);
    } catch (...) {
        m_running = false;
        m_socket.close();
        throw;
    }
}

void FailureDetector::stop() {
    m_running = false;

    if (m_thread.joinable()) {
        m_thread.join();
    }

    m_socket.close();
}

void FailureDetector::update_peers(const std::vector<NodeInfo>& peers) {
    std::lock_guard<std::mutex> lk(m_mtx);

    std::unordered_map<NodeId, PeerState> updated;
    auto                                  now = Clock::now();

    for (const auto& peer : peers) {
        if (peer.id == m_local_id) continue;

        PeerState state{peer.hb, now, false};
        if (auto it = m_peers.find(peer.id); it != m_peers.end()) {
            state.last_seen = it->second.last_seen;
            state.failed    = it->second.failed;
        }
        updated.emplace(peer.id, std::move(state));
    }

    m_peers = std::move(updated);
}

bool FailureDetector::is_alive(NodeId id) const {
    if (id == m_local_id) return true;

    std::lock_guard<std::mutex> lk(m_mtx);

    auto it = m_peers.find(id);

    return it != m_peers.end() && !it->second.failed;
}

void FailureDetector::send_heartbeats() {
    std::vector<Endpoint> targets;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        targets.reserve(m_peers.size());
        for (const auto& [_, peer] : m_peers) {
            if (!peer.failed) targets.push_back(peer.hb);
        }
    }

    for (const auto& ep : targets) {
        m_socket.send_to(m_hb_pkt.data(), m_hb_pkt.size(), ep.ip, ep.port);
    }
}

void FailureDetector::receive_heartbeats() {
    uint8_t buffer[256];

    // Limit packets processed per iteration.
    for (int i = 0; i < 64 && m_running; ++i) {
        auto received =
            recvfrom(m_socket.fd(), buffer, sizeof(buffer), MSG_DONTWAIT, nullptr, nullptr);

        if (received <= 0) break;

        const auto   header_len = static_cast<size_t>(received);
        PacketHeader header{};

        if (!decode_header(buffer, header_len, header)) continue;
        if (header.type != MsgType::Heartbeat) continue;

        if (header.payload_len != sizeof(HbPayload) ||
            header_len != sizeof(PacketHeader) + sizeof(HbPayload)) {
            continue;
        }

        HbPayload payload{};
        std::memcpy(&payload, buffer + sizeof(PacketHeader), sizeof(payload));

        NodeId sender = ntohl(payload.sender_id);

        if (sender != header.sender_id || sender == m_local_id) {
            continue;
        }

        std::lock_guard<std::mutex> lk(m_mtx);

        auto it = m_peers.find(sender);

        if (it != m_peers.end() && !it->second.failed) {
            it->second.last_seen = Clock::now();
        }
    }
}

void FailureDetector::check_failures() {
    const auto timeout = std::chrono::milliseconds(kHbIntervalMs * kHbMissLimit);

    std::vector<NodeId> failed_nodes;

    {
        std::lock_guard<std::mutex> lk(m_mtx);
        auto                        now = Clock::now();

        for (auto& [id, peer] : m_peers) {
            if (peer.failed) continue;

            if (now - peer.last_seen >= timeout) {
                peer.failed = true;
                failed_nodes.push_back(id);
            }
        }
    }

    // Invoke callbacks outside the mutex.
    for (NodeId id : failed_nodes) {
        if (!m_running) break;

        if (m_on_fail) {
            m_on_fail(id);
        }
    }
}

void FailureDetector::monitor_loop() {
    const auto interval = std::chrono::milliseconds(kHbIntervalMs);

    auto next_send = Clock::now();

    while (m_running) {
        auto now = Clock::now();

        if (now >= next_send) {
            send_heartbeats();
            next_send += interval;
            if (next_send <= now) next_send = now + interval;
        }

        pollfd pfd{};
        pfd.fd     = m_socket.fd();
        pfd.events = POLLIN;

        auto remaining_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(next_send - Clock::now()).count();
        int timeout_ms = static_cast<int>(std::clamp<int64_t>(remaining_ms, 1, 50));

        int ready = poll(&pfd, 1, timeout_ms);

        if (!m_running) break;

        if (ready > 0 && (pfd.revents & POLLIN)) {
            receive_heartbeats();
        }

        check_failures();
    }
}

}  // namespace ss
