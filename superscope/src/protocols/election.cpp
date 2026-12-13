#include "protocols/election.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include <optional>
#include "logger.h"
#include "network/framing.h"
#include "network/messages.h"

namespace ss {

namespace {

enum class ElectionMessageType : uint8_t {
    Candidate = 1,
    Leader    = 2,
};

std::vector<uint8_t> make_message(ElectionMessageType type, NodeId id) {
    const uint32_t       network_id = htonl(id);
    std::vector<uint8_t> payload(1 + sizeof(network_id));
    payload[0] = static_cast<uint8_t>(type);
    std::memcpy(payload.data() + 1, &network_id, sizeof(network_id));
    return payload;
}

bool parse_message(const std::vector<uint8_t>& payload, ElectionMessageType& type, NodeId& id) {
    if (payload.size() != 1 + sizeof(uint32_t)) return false;
    if (payload[0] != static_cast<uint8_t>(ElectionMessageType::Candidate) &&
        payload[0] != static_cast<uint8_t>(ElectionMessageType::Leader)) {
        return false;
    }

    uint32_t network_id = 0;
    std::memcpy(&network_id, payload.data() + 1, sizeof(network_id));
    type = static_cast<ElectionMessageType>(payload[0]);
    id   = ntohl(network_id);
    return true;
}

}  // namespace

Election::Election(NodeId local_id, OnLeaderElected on_elected)
    : m_local_id(local_id),
      m_send([this](const Endpoint& dst, const std::vector<uint8_t>& msg) { send_msg(dst, msg); }),
      m_on_elected(std::move(on_elected)),
      m_ring(local_id) {}

Election::Election(NodeId local_id, SendFn send_fn, OnLeaderElected on_elected)
    : m_local_id(local_id),
      m_send(std::move(send_fn)),
      m_on_elected(std::move(on_elected)),
      m_ring(local_id) {}

Election::~Election() {
    stop();
}

void Election::start(uint16_t tcp_port) {
    m_srv     = Socket::tcp_server(tcp_port);
    m_running = true;
    m_thr     = std::thread(&Election::recv_loop, this);
}

uint16_t Election::bound_port() const {
    return m_srv.local_port();
}

void Election::stop() {
    m_running = false;
    m_srv.close();
    if (m_thr.joinable()) m_thr.join();
}

void Election::recv_loop() {
    while (m_running) {
        sockaddr_in pa{};
        socklen_t   pl  = sizeof(pa);
        int         pfd = accept(m_srv.fd(), (sockaddr*)&pa, &pl);
        if (pfd < 0) break;
        Socket::set_timeouts(pfd, 1000, 1000);
        std::vector<uint8_t> frm;

        bool ok = recv_framed(pfd, frm);
        ::close(pfd);

        if (ok) {
            PacketHeader h{};
            if (decode_header(frm.data(), frm.size(), h) && h.type == MsgType::ElectionMsg) {
                std::vector<uint8_t> payload(frm.begin() + sizeof(PacketHeader), frm.end());
                on_message_lcr(payload);
            }
        }
    }
}

void Election::send_msg(const Endpoint& dst, const std::vector<uint8_t>& payload) {
    auto pkt = build_packet(MsgType::ElectionMsg, m_local_id, payload.data(), payload.size());

    try {
        Socket c = Socket::tcp_client(dst.ip, dst.port);
        if (!send_framed(c.fd(), pkt)) {
            SS_SERVER_WARN(m_local_id, "election send_framed to {}:{} failed", dst.ip, dst.port);
        }
    } catch (const std::exception& e) {
        SS_SERVER_WARN(m_local_id, "election send to {}:{} failed ({})", dst.ip, dst.port,
                       e.what());
    }
}

void Election::reset() {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_in_progress = false;
    m_announced   = false;
}

void Election::start_election() {
    std::optional<Endpoint> destination;
    bool                    elect_self = false;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        if (m_in_progress) return;

        auto ids = m_ring.all_ids();
        if (ids.empty() || (ids.size() == 1 && ids[0] == m_local_id)) {
            elect_self = true;
        } else if (auto next = m_ring.next_hop()) {
            m_in_progress = true;
            destination   = *next;
        }
    }

    if (elect_self) {
        SS_SERVER_INFO(m_local_id, "no other satellites found, self-elected as LEADER");
        if (m_on_elected) m_on_elected(m_local_id);
    } else if (destination && m_send) {
        SS_SERVER_INFO(m_local_id, "running election, sending Candidate({}) to {}:{}", m_local_id,
                       destination->ip, destination->port);
        m_send(*destination, make_message(ElectionMessageType::Candidate, m_local_id));
    }
}

void Election::on_message_lcr(const std::vector<uint8_t>& payload) {
    ElectionMessageType type{};
    NodeId              message_id = 0;
    if (!parse_message(payload, type, message_id)) return;

    std::optional<Endpoint> destination;
    std::optional<NodeId>   elected;
    ElectionMessageType     forward_type = type;
    NodeId                  forward_id   = message_id;

    {
        std::lock_guard<std::mutex> lk(m_mtx);
        auto                        next = m_ring.next_hop();
        if (!next) return;

        if (type == ElectionMessageType::Candidate) {
            if (message_id == m_local_id) {
                m_in_progress = false;
                if (!m_announced) {
                    m_announced = true;
                    elected     = m_local_id;
                }
                forward_type = ElectionMessageType::Leader;
                forward_id   = m_local_id;
                destination  = *next;
            } else if (message_id > m_local_id) {
                m_in_progress = true;
                destination   = *next;
            } else if (!m_in_progress) {
                m_in_progress = true;
                forward_id    = m_local_id;
                destination   = *next;
            }
        } else {
            m_in_progress = false;
            if (message_id == m_local_id) return;
            elected     = message_id;
            destination = *next;
        }
    }

    if (destination) {
        if (type == ElectionMessageType::Candidate) {
            if (message_id == m_local_id) {
                SS_SERVER_INFO(m_local_id, "won election, announcing Leader({}) to {}:{}",
                               forward_id, destination->ip, destination->port);
            } else if (message_id > m_local_id) {
                SS_SERVER_INFO(m_local_id, "running election, forwarding Candidate({}) to {}:{}",
                               forward_id, destination->ip, destination->port);
            } else {
                SS_SERVER_INFO(m_local_id,
                               "running election, replacing Candidate({}) with {} -> {}:{}",
                               message_id, forward_id, destination->ip, destination->port);
            }
        } else {
            SS_SERVER_INFO(m_local_id, "accepted Leader({}), forwarding to {}:{}", forward_id,
                           destination->ip, destination->port);
        }
    }
    if (elected && m_on_elected) m_on_elected(*elected);
    if (destination && m_send) m_send(*destination, make_message(forward_type, forward_id));
}

bool Election::update_members(const std::vector<NodeInfo>& members) {
    std::lock_guard<std::mutex> lk(m_mtx);
    auto                        before = m_ring.all_ids();
    m_ring.set_members(members);
    return m_ring.all_ids() != before && m_in_progress;
}

void Election::on_membership_changed(const std::vector<NodeInfo>& members) {
    if (update_members(members)) {
        reset();
        SS_SERVER_INFO(m_local_id, "membership changed mid-election, restarting election");
        start_election();
    }
}

bool Election::in_progress() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_in_progress;
}

}  // namespace ss
