#include "protocols/failure.h"
#include "network/messages.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <poll.h>
#include <cstring>
#include <utility>

namespace ss {

FailureDetector::FailureDetector(NodeId local_id, const Endpoint& bind_ep, OnNodeFailed on_fail)
    : m_local_id(local_id), m_bind_ep(bind_ep), m_on_fail(std::move(on_fail)) {}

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
    auto now = Clock::now();

    for (const auto& peer : peers) {
        if (peer.id == m_local_id) continue;

        auto it = m_peers.find(peer.id);

        if (it != m_peers.end()) {
            updated.emplace(peer.id, it->second);
            updated.at(peer.id).info = peer;
        } else {
            updated.emplace(peer.id, PeerState{peer, now, false});
        }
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
    PacketHeader header{};
    header.magic[0] = 'S';
    header.magic[1] = 'S';
    header.type = MsgType::Heartbeat;
    header.sender_id = m_local_id;
    header.payload_len = sizeof(HbPayload);

    auto packet = encode_header(header);

    HbPayload payload{};
    payload.sender_id = htonl(m_local_id);

    const auto* bytes =
        reinterpret_cast<const uint8_t*>(&payload);

    packet.insert(packet.end(), bytes, bytes + sizeof(payload));

    std::lock_guard<std::mutex> lk(m_mtx);

    for (const auto& [id, peer] : m_peers) {
        if (peer.failed) continue;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(peer.info.hb.port);

        if (inet_pton(AF_INET, peer.info.hb.ip.c_str(),
                      &addr.sin_addr) != 1) {
            continue;
        }

        sendto(m_socket.fd(), packet.data(), packet.size(),
               MSG_DONTWAIT,
               reinterpret_cast<sockaddr*>(&addr),
               sizeof(addr));
    }
}

void FailureDetector::receive_heartbeats() {
    uint8_t buffer[256];

    // Limit packets processed per iteration.
    for (int i = 0; i < 64 && m_running; ++i) {
        auto received = recvfrom(
            m_socket.fd(), buffer, sizeof(buffer),
            MSG_DONTWAIT, nullptr, nullptr);

        if (received <= 0) break;

        PacketHeader header{};

        if (!decode_header(buffer, received, header)) {
            continue;
        }

        if (header.type != MsgType::Heartbeat) {
            continue;
        }

        if (header.payload_len != sizeof(HbPayload) ||
            received != sizeof(PacketHeader) + sizeof(HbPayload)) {
            continue;
        }

        HbPayload payload{};
        std::memcpy(&payload, buffer + sizeof(PacketHeader),
                    sizeof(payload));

        NodeId sender = ntohl(payload.sender_id);

        if (sender != header.sender_id ||
            sender == m_local_id) {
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
    const auto timeout = std::chrono::milliseconds(
        kHbIntervalMs * kHbMissLimit);

    std::vector<NodeId> failed_nodes;

    {
        std::lock_guard<std::mutex> lk(m_mtx);
        auto now = Clock::now();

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
    const auto interval =
        std::chrono::milliseconds(kHbIntervalMs);

    auto next_send = Clock::now();

    while (m_running) {
        auto now = Clock::now();

        if (now >= next_send) {
            send_heartbeats();
            next_send = now + interval;
        }

        pollfd pfd{};
        pfd.fd = m_socket.fd();
        pfd.events = POLLIN;

        int ready = poll(&pfd, 1, 50);

        if (!m_running) break;

        if (ready > 0 && (pfd.revents & POLLIN)) {
            receive_heartbeats();
        }

        check_failures();
    }
}

} // namespace ss
