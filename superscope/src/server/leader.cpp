#include "server/leader.h"
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <chrono>
#include "imaging.h"
#include "network/framing.h"

namespace ss {

LeaderCtx::LeaderCtx(NodeId id, uint16_t cp, const std::string& mg, uint16_t mp)
    : m_id(id),
      m_mcast_group(mg),
      m_mcast_port(mp),
      m_seq(id),
      m_srv_sock(Socket::tcp_server(cp)) {}

LeaderCtx::~LeaderCtx() { stop(); }

void LeaderCtx::start() {
    m_running = true;
    m_seq.start(m_mcast_group, m_mcast_port);
    m_accept_thr = std::thread(&LeaderCtx::accept_loop, this);
}

void LeaderCtx::stop() {
    m_running = false;
    m_queue_cv.notify_all();
    m_tiles_cv.notify_all();
    m_srv_sock.close();
    if (m_accept_thr.joinable()) m_accept_thr.join();
    m_seq.stop();
}

void LeaderCtx::update_members(const std::vector<NodeId>& ids) {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    m_member_ids = ids;
    m_seq.update_members(ids);
}

SeqNum LeaderCtx::issue_capture() {
    return m_seq.broadcast_capture();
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
        Socket::set_timeouts(cfd, 5000, 5000);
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
        send_framed(fd, build_packet(MsgType::QueueStatus, m_id, &wire, sizeof(wire)));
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
        SeqNum              last = issue_capture();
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
            size_t npix = static_cast<size_t>(ready->w) * ready->h;
            Image  img{.width = ready->w, .height = ready->h, .buffer = {}};
            if (ready->pixels.size() == npix * 4) {
                img.buffer.resize(npix * 3);
                for (size_t i = 0; i < npix; ++i) {
                    float w               = std::max(1.0f, ready->pixels[i * 4 + 3]);
                    img.buffer[i * 3 + 0] = ready->pixels[i * 4 + 0] / w;
                    img.buffer[i * 3 + 1] = ready->pixels[i * 4 + 1] / w;
                    img.buffer[i * 3 + 2] = ready->pixels[i * 4 + 2] / w;
                }
            } else {
                img.buffer = std::move(ready->pixels);
            }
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
