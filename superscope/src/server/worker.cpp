#include "server/worker.h"
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <cstring>
#include "logger.h"
#include "network/messages.h"

namespace ss {

WorkerCtx::WorkerCtx(NodeId id, const CameraFOV& fov, const OrbitalCoords& orbit,
                     const std::string& mg, uint16_t mp, uint16_t trp,
                     Aggregator::OnResultReady on_result)
    : m_id(id),
      m_orbit(orbit),
      m_mcast_group(mg),
      m_mcast_port(mp),
      m_tile_recv_port(trp),
      m_sensor(fov),
      m_hbq(1,
            [this](SeqNum s) { SS_SERVER_WARN(m_id, "NACK seq={}", s); },
            [this](SeqNum s, const std::vector<uint8_t>& p) { on_capture(s, p); }),
      m_agg(id, std::move(on_result)),
      m_mcast_sock(Socket::mcast_recv(mg, mp)) {}

WorkerCtx::~WorkerCtx() { stop(); }

void WorkerCtx::start() {
    m_running   = true;
    m_mcast_thr = std::thread(&WorkerCtx::mcast_loop, this);
    m_agg.start(m_tile_recv_port);
}

void WorkerCtx::stop() {
    m_running = false;
    m_mcast_sock.close();
    m_agg.stop();
    if (m_mcast_thr.joinable()) m_mcast_thr.join();
}

void WorkerCtx::update_topology(const std::vector<NodeInfo>& members, NodeId leader_id) {
    m_agg.update_topology(members, leader_id);
}

void WorkerCtx::mcast_loop() {
    uint8_t buf[2048];
    while (m_running) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int fd = m_mcast_sock.fd();
        if (fd < 0) break;
        FD_SET(fd, &rfds);
        timeval tv{0, 500000};
        if (select(fd + 1, &rfds, nullptr, nullptr, &tv) <= 0) continue;

        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n < (ssize_t)sizeof(PacketHeader)) continue;
        PacketHeader h{};
        if (!decode_header(buf, (size_t)n, h)) continue;
        if (h.type != MsgType::CaptureCmd || h.payload_len < sizeof(CapturePayload)) continue;
        CapturePayload cp{};
        std::memcpy(&cp, buf + sizeof(PacketHeader), sizeof(cp));
        uint32_t hi, lo;
        std::memcpy(&hi, &cp.seq_num, 4);
        std::memcpy(&lo, (uint8_t*)&cp.seq_num + 4, 4);
        SeqNum               seq = ((uint64_t)ntohl(hi) << 32) | ntohl(lo);
        std::vector<uint8_t> pl(buf + sizeof(PacketHeader),
                                buf + sizeof(PacketHeader) + h.payload_len);
        m_hbq.insert(seq, std::move(pl));
    }
}

void WorkerCtx::on_capture(SeqNum seq, const std::vector<uint8_t>&) {
    Tile local = m_sensor.capture(m_id, seq, m_orbit);
    m_agg.submit_local(local);
}

}  // namespace ss
