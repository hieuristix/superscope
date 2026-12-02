#include "server/leader.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include "imaging.h"
#include "network/framing.h"

namespace ss {

LeaderCtx::LeaderCtx(NodeId id, uint16_t cp, const std::string& mg, uint16_t mp)
    : m_id(id),
      m_mcast_group(mg),
      m_mcast_port(mp),
      m_srv_sock(Socket::tcp_server(cp)),
      m_mcast_sock(Socket::mcast_sender(mg)) {}

LeaderCtx::~LeaderCtx() { stop(); }

void LeaderCtx::start() {
    m_running    = true;
    m_accept_thr = std::thread(&LeaderCtx::accept_loop, this);
}

void LeaderCtx::stop() {
    m_running = false;
    m_queue_cv.notify_all();
    m_tiles_cv.notify_all();
    m_srv_sock.close();
    if (m_accept_thr.joinable()) m_accept_thr.join();
}

void LeaderCtx::update_members(const std::vector<NodeId>& ids) {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    m_member_ids = ids;
}

void LeaderCtx::issue_capture() {
    SeqNum         s   = m_seq.next_seq();
    LogicalTs      t   = m_seq.next_ts();
    CapturePayload p{};
    uint32_t       shi = htonl((uint32_t)(s >> 32));
    uint32_t       slo = htonl((uint32_t)(s & 0xFFFFFFFF));
    uint32_t       thi = htonl((uint32_t)(t >> 32));
    uint32_t       tlo = htonl((uint32_t)(t & 0xFFFFFFFF));
    std::memcpy(&p.seq_num, &shi, 4);
    std::memcpy((uint8_t*)&p.seq_num + 4, &slo, 4);
    std::memcpy(&p.logical_ts, &thi, 4);
    std::memcpy((uint8_t*)&p.logical_ts + 4, &tlo, 4);

    PacketHeader h = {
        .magic       = {'S', 'S'},
        .type        = MsgType::CaptureCmd,
        ._pad        = 0,
        .sender_id   = m_id,
        .payload_len = sizeof(p),
    };
    auto hb = encode_header(h);
    hb.insert(hb.end(), (uint8_t*)&p, (uint8_t*)&p + sizeof(p));

    sockaddr_in d{};
    d.sin_family = AF_INET;
    d.sin_port   = htons(m_mcast_port);
    inet_pton(AF_INET, m_mcast_group.c_str(), &d.sin_addr);
    sendto(m_mcast_sock.fd(), hb.data(), hb.size(), 0, (sockaddr*)&d, sizeof(d));
}

void LeaderCtx::on_final_tile(const Tile& t) {
    {
        std::lock_guard<std::mutex> lk(m_tiles_mtx);
        m_tiles[t.seq] = t;
    }
    m_tiles_cv.notify_all();
}

QueueStatusPayload LeaderCtx::queue_status(NodeId client_id) {
    std::lock_guard<std::mutex> lk(m_queue_mtx);
    QueueStatusPayload          st = {
        .position = 0,
        .total    = (uint32_t)m_job_queue.size(),
    };
    for (size_t i = 0; i < m_job_queue.size(); ++i) {
        if (m_job_queue[i] == client_id) {
            st.position = (uint32_t)(i + 1);
            break;
        }
    }
    return st;
}

void LeaderCtx::accept_loop() {
    while (m_running) {
        sockaddr_in ca{};
        socklen_t   cl  = sizeof(ca);
        int         cfd = accept(m_srv_sock.fd(), (sockaddr*)&ca, &cl);
        if (cfd < 0) break;
        std::thread([this, cfd]() {
            handle_client(cfd);
            ::close(cfd);
        }).detach();
    }
}

void LeaderCtx::handle_client(int fd) {
    std::vector<uint8_t> req;
    if (!recv_framed(fd, req)) return;

    PacketHeader h{};
    if (!decode_header(req.data(), req.size(), h)) return;

    if (h.type == MsgType::QueueQuery) {
        QueueStatusPayload st   = queue_status(h.sender_id);
        QueueStatusPayload wire = {
            .position = htonl(st.position),
            .total    = htonl(st.total),
        };
        PacketHeader rh = {
            .magic       = {'S', 'S'},
            .type        = MsgType::QueueStatus,
            ._pad        = 0,
            .sender_id   = m_id,
            .payload_len = sizeof(wire),
        };
        auto out = encode_header(rh);
        out.insert(out.end(), (uint8_t*)&wire, (uint8_t*)&wire + sizeof(wire));
        send_framed(fd, out);
        return;
    }

    if (h.type == MsgType::SwarmQuery) {
        std::vector<NodeId> ids;
        {
            std::lock_guard<std::mutex> lk(m_members_mtx);
            ids = m_member_ids.empty() ? std::vector<NodeId>{m_id} : m_member_ids;
        }
        SwarmStatusPayload st = {
            .size = htonl((uint32_t)ids.size()),
        };
        uint32_t     plen = (uint32_t)(sizeof(st) + ids.size() * sizeof(uint32_t));
        PacketHeader rh   = {
            .magic       = {'S', 'S'},
            .type        = MsgType::SwarmStatus,
            ._pad        = 0,
            .sender_id   = m_id,
            .payload_len = plen,
        };
        auto out = encode_header(rh);
        out.insert(out.end(), (uint8_t*)&st, (uint8_t*)&st + sizeof(st));
        for (NodeId nid : ids) {
            uint32_t be = htonl(nid);
            out.insert(out.end(), (uint8_t*)&be, (uint8_t*)&be + sizeof(be));
        }
        send_framed(fd, out);
        return;
    }

    if (h.type != MsgType::JobRequest) return;

    {
        std::unique_lock<std::mutex> lk(m_queue_mtx);
        m_job_queue.push_back(h.sender_id);
        m_queue_cv.wait(lk, [&]() {
            return !m_running || (!m_job_queue.empty() && m_job_queue.front() == h.sender_id);
        });
    }

    if (m_running) {
        issue_capture();
        SeqNum              last = m_seq.current_seq() - 1;
        std::optional<Tile> ready;
        {
            std::unique_lock<std::mutex> lk(m_tiles_mtx);
            m_tiles_cv.wait_for(lk, std::chrono::seconds(30), [&]() {
                return !m_running || m_tiles.count(last) > 0;
            });
            if (auto it = m_tiles.find(last); it != m_tiles.end()) {
                ready = std::move(it->second);
                m_tiles.erase(it);
            }
        }
        if (ready) {
            Image img = {
                .width  = ready->w,
                .height = ready->h,
                .buffer = std::move(ready->pixels),
            };
            send_framed(fd, encode_ppm(img));
        }
    }

    {
        std::lock_guard<std::mutex> lk(m_queue_mtx);
        if (!m_job_queue.empty() && m_job_queue.front() == h.sender_id) m_job_queue.pop_front();
    }
    m_queue_cv.notify_all();
}

}  // namespace ss
