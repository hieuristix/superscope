#include "protocols/sequencer.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <cstdint>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include "logger.h"
#include "network/messages.h"
#include "network/types.h"
#include <sys/select.h>
#include <sys/socket.h>

namespace ss {

static void put_u64(uint64_t val, void* dst){
    uint32_t val_hi = htonl((uint32_t)(val >> 32));
    uint32_t val_lo = htonl((uint32_t)(val & 0xFFFFFFFF));
    std::memcpy(dst, &val_hi, 4);
    std::memcpy((uint8_t*)dst + 4, &val_lo, 4);
}

static uint64_t get_u64(const void* src){
    uint32_t hi, lo;
    std::memcpy(&hi, src, 4);
    std::memcpy(&lo, (const uint8_t*)src + 4, 4);
    return ((uint64_t)ntohl(hi) << 32) | ntohl(lo); 
}

static Socket make_mcast_socket(std::string& group, uint16_t port) {
    Socket s = (port == 0)
        ? Socket::udp_listener(0, true)
        : Socket::mcast_recv(group, port);
    int on = 1;
    uint8_t ttl = 1;
    setsockopt(s.fd(), IPPROTO_IP, IP_MULTICAST_LOOP, &on,  sizeof(on));
    setsockopt(s.fd(), IPPROTO_IP, IP_MULTICAST_TTL,  &ttl, sizeof(ttl));
    in_addr iface{};
    inet_pton(AF_INET, detect_local_ipv4().c_str(), &iface);
    setsockopt(s.fd(), IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface));
    return s;
}

static std::vector<uint8_t> make_pkt(MsgType type, NodeId sender, const void* p, size_t plen) {
    PacketHeader h = {
        .magic       = {'S', 'S'},
        .type        = type,
        ._pad        = 0,
        .sender_id   = sender,
        .payload_len = (uint32_t)plen,
    };
    auto hb = encode_header(h);
    std::vector<uint8_t> out = hb;
    if (p && plen) out.insert(out.end(), (const uint8_t*)p, (const uint8_t*)p + plen);
    return out;
}

// Limit history size by a number
static constexpr size_t kMaxHistory = 256;

// Default constructor
Sequencer::Sequencer(NodeId node_id)
    : m_local_id(node_id)
    , m_send([this](const std::vector<uint8_t>& pkt) { send_raw(pkt); }) {}

// Constructor with custom send function
Sequencer::Sequencer(NodeId node_id, SendFn send_fn)
    : m_local_id(node_id)
    , m_send(std::move(send_fn)) {}

// Destroyer
Sequencer::~Sequencer(){
    stop();
}

// Get current sequence (keep mutex)
SeqNum Sequencer::current_seq() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_seq;
}

// Get history size (keep mutex)
size_t Sequencer::history_size() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_history.size();
}

void Sequencer::start(const std::string& mcast_group, uint16_t mcast_port){
    m_ip_group = mcast_group;
    m_ip_group_port = mcast_port;
    m_sock = make_mcast_socket(m_ip_group,m_ip_group_port);
    m_running = true;
    m_thr = std::thread(&Sequencer::recv_loop, this);
}

void Sequencer::stop(){
    m_running = false;
    if(m_thr.joinable()) m_thr.join();
    m_sock.close();
}

// Capture what is broadcasted, use locks
SeqNum Sequencer::broadcast_capture() {
    SeqNum seq = 0;
    std::vector<uint8_t> pkt;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        seq = m_seq++;
        LogicalTs ts = m_ts++;
        CapturePayload payload;
        put_u64(seq, &payload.seq_num);
        put_u64(ts, &payload.logical_ts);
        pkt = make_pkt(MsgType::CaptureCmd, m_local_id, &payload, sizeof(payload));
        m_history[seq] = pkt;
        prune_history_locked();
    }
    if (m_send) m_send(pkt);
    return seq;
}

void Sequencer::broadcast_sync() {
    std::vector<uint8_t> pkt;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        SeqPayload payload;
        put_u64(m_seq - 1, &payload.seq_num);
        pkt = make_pkt(MsgType::SeqSync, m_local_id, &payload, sizeof(payload));
    }
    if (m_send) m_send(pkt);
}

// handle incoming RetransmitReq and SeqAck
void Sequencer::on_packet(const uint8_t* data, size_t len){
    PacketHeader h{};
    if(!decode_header(data, len, h)) return;
    if(len < sizeof(PacketHeader) + sizeof(SeqPayload) || h.payload_len < sizeof(SeqPayload)) return;

    SeqNum seq = get_u64(data + sizeof(PacketHeader));

    if(h.type == MsgType::RetransmitReq){
        // Retransmiting packet
        std::vector<uint8_t> pkt;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            auto it = m_history.find(seq);
            if(it != m_history.end()) pkt = it->second;
        }
        // The sending does not hold the mutex, no need
        if(!pkt.empty()){
            if(m_send) m_send(pkt);
            SS_SERVER_INFO(m_local_id, "resent seq={} to node={}", seq, h.sender_id);
        } else {
            SS_SERVER_WARN(m_local_id, "no history for seq={} requested by node={}", seq, h.sender_id);
        }
    } else if(h.type == MsgType::SeqAck){
        // Get latest received packet of the sender (never our own ack)
        if(h.sender_id == m_local_id) return;
        std::lock_guard<std::mutex> lk(m_mtx);
        m_worker_acks[h.sender_id] = std::max(m_worker_acks[h.sender_id], seq);
        prune_history_locked();
    }
}

// adds new workers baseline latest_issued,
// removes crashed workers and triggers any prunning
void Sequencer::update_members(const std::vector<NodeId>& ids){
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        std::unordered_set<NodeId> ids_set(ids.begin(), ids.end());
        for(NodeId id : ids){
            if(id == m_local_id) continue;

            // If no key found, initialize it
            if(m_worker_acks.find(id) == m_worker_acks.end()){
                m_worker_acks[id] = m_seq - 1;
            }
        }

        std::erase_if(m_worker_acks, [&](const auto& kv){
            return !ids_set.count(kv.first);
        });

        prune_history_locked();
    }
}

// Clear history
void Sequencer::prune_history_locked(){
    if(!m_worker_acks.empty()){
        SeqNum minSeq = UINT64_MAX;
        for(const auto& kv : m_worker_acks){
            minSeq = std::min(minSeq, kv.second);
        }

        while(!m_history.empty() && m_history.begin()->first <= minSeq){
            m_history.erase(m_history.begin());
        }
    }

    // cap runs even with no workers (lone leader)
    while(m_history.size() > kMaxHistory){
        m_history.erase(m_history.begin());
    }
}

void Sequencer::send_raw(const std::vector<uint8_t>& payload){
    if(!m_sock.valid()) return;

    sockaddr_in d{};
    d.sin_family = AF_INET;
    d.sin_port = htons(m_ip_group_port);
    inet_pton(AF_INET, m_ip_group.c_str(), &d.sin_addr);
    sendto(m_sock.fd(), payload.data(), payload.size(), 0, (sockaddr*)&d, sizeof(d));
}

void Sequencer::recv_loop(){
    uint8_t buf[2048];
    auto last_sync = std::chrono::steady_clock::now();

    while(m_running){
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(m_sock.fd(), &rfds);
        timeval tv{0, 250000};
        if(select(m_sock.fd() + 1, &rfds, nullptr, nullptr, &tv) > 0){
            ssize_t n = recv(m_sock.fd(), buf, sizeof(buf), 0);
            if(n > 0) on_packet(buf, (size_t)n);
        }

        if(std::chrono::steady_clock::now() - last_sync >= std::chrono::milliseconds(500)){
            broadcast_sync();
            last_sync = std::chrono::steady_clock::now();
        }
    }
}

std::vector<std::pair<SeqNum, std::vector<uint8_t>>> HoldBackQueue::drain_locked(){
    std::vector<std::pair<SeqNum, std::vector<uint8_t>>> out;
    while(true){
        auto it = m_buf.find(m_expected);
        if(it == m_buf.end()) break;
        out.emplace_back(m_expected, std::move(it->second));
        m_buf.erase(it);
        m_last_nack.erase(m_expected);
        ++m_expected;
    }
    return out;
}

std::vector<std::vector<uint8_t>> HoldBackQueue::collect_nacks_locked(){
    std::vector<std::vector<uint8_t>> out;
    if(!m_synced || m_highest_seen < m_expected) return out;

    auto now = std::chrono::steady_clock::now();
    for(SeqNum gap = m_expected; gap <= m_highest_seen; ++gap){
        if(m_buf.count(gap)) continue;

        auto it = m_last_nack.find(gap);
        if(it != m_last_nack.end() && now - it->second < std::chrono::milliseconds(200)) continue;
        m_last_nack[gap] = now;

        SeqPayload payload;
        put_u64(gap, &payload.seq_num);
        out.push_back(make_pkt(MsgType::RetransmitReq, m_local_id, &payload, sizeof(payload)));
    }
    return out;
}

// Constructors
HoldBackQueue::HoldBackQueue(NodeId local_id, DeliverFn deliver)
    : m_local_id(local_id)
    , m_send([this](const std::vector<uint8_t>& pkt) { send_raw(pkt); })
    , m_deliver(std::move(deliver)) {}

HoldBackQueue::HoldBackQueue(NodeId local_id, SendFn send_fn, DeliverFn deliver)
    : m_local_id(local_id)
    , m_send(std::move(send_fn))
    , m_deliver(std::move(deliver)) {}

HoldBackQueue::~HoldBackQueue(){
    stop();
}

SeqNum HoldBackQueue::expected_seq() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_expected;
}

// Reset with new leader
void HoldBackQueue::on_leader_changed(NodeId leader_id){
    std::lock_guard<std::mutex> lk(m_mtx);
    if(leader_id == m_leader_id) return;
    m_leader_id = leader_id;
    m_synced  = false;
    m_expected = 1;
    m_highest_seen = 0;
    m_buf.clear();
    m_last_nack.clear();
}

// Send the latest payload (with lock)
void HoldBackQueue::broadcast_ack(){
    std::vector<uint8_t> pkt;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        if(!m_synced) return;
        SeqPayload payload;
        put_u64(m_expected - 1, &payload.seq_num);
        pkt = make_pkt(MsgType::SeqAck, m_local_id, &payload, sizeof(payload));
    }
    if(m_send) m_send(pkt);
}

// Send the retries
void HoldBackQueue::retry_nacks(){
    std::vector<std::vector<uint8_t>> nacks;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        nacks = collect_nacks_locked();
    }
    if(m_send)
        for(const auto& pkt : nacks) m_send(pkt);
}

// Work with received packages
void HoldBackQueue::on_packet(const uint8_t* data, size_t len){
    PacketHeader h{};
    // If no header
    if(!decode_header(data, len, h)) return;

    // Skip if failed
    if(h.type == MsgType::CaptureCmd){
        if(h.payload_len < sizeof(CapturePayload)) return;
    } else if(h.type == MsgType::SeqSync){
        if(h.payload_len < sizeof(SeqPayload)) return;
    } else {
        return;
    }
    if(len < sizeof(PacketHeader) + h.payload_len) return;

    SeqNum seq = get_u64(data + sizeof(PacketHeader));
    std::vector<uint8_t> pl(data + sizeof(PacketHeader),
                            data + sizeof(PacketHeader) + h.payload_len);

    std::vector<std::pair<SeqNum, std::vector<uint8_t>>> ready;
    std::vector<std::vector<uint8_t>> nacks;
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        if(m_leader_id == 0) m_leader_id = h.sender_id;
        else if(h.sender_id != m_leader_id) return;

        if(h.type == MsgType::CaptureCmd){
            if(seq < m_expected) return; // already delivered
            m_synced = true;
            m_highest_seen = std::max(m_highest_seen, seq);
            m_buf[seq] = std::move(pl);
            ready = drain_locked();
            nacks = collect_nacks_locked();
        } else {
            if(!m_synced){
                // late joiner should adopt the leader's latest issued seq
                m_synced = true;
                m_expected  = std::max(m_expected, seq + 1);
                m_highest_seen = std::max(m_highest_seen, seq);
                std::erase_if(m_buf, [&](const auto& kv) { return kv.first < m_expected; });
            } else {
                // the leader issued up to seq, so nack anything missing
                m_highest_seen = std::max(m_highest_seen, seq);
                nacks          = collect_nacks_locked();
            }
        }
    }

    if(m_deliver)
        for(auto& [s, p] : ready) m_deliver(s, p);
    if(m_send)
        for(const auto& pkt : nacks) m_send(pkt);
}

void HoldBackQueue::start(const std::string& mcast_group, uint16_t mcast_port){
    m_ip_group = mcast_group;
    m_ip_group_port = mcast_port;
    m_sock = make_mcast_socket(m_ip_group, m_ip_group_port);
    m_running = true;
    m_thr = std::thread(&HoldBackQueue::recv_loop, this);
}

void HoldBackQueue::stop(){
    m_running = false;
    if(m_thr.joinable()) m_thr.join();
    m_sock.close();
}

// Raw send
void HoldBackQueue::send_raw(const std::vector<uint8_t>& payload){
    if(!m_sock.valid()) return;

    sockaddr_in d{};
    d.sin_family = AF_INET;
    d.sin_port   = htons(m_ip_group_port);
    inet_pton(AF_INET, m_ip_group.c_str(), &d.sin_addr);
    sendto(m_sock.fd(), payload.data(), payload.size(), 0, (sockaddr*)&d, sizeof(d));
}

void HoldBackQueue::recv_loop(){
    uint8_t buf[2048];
    auto last_nack = std::chrono::steady_clock::now();
    auto last_ack  = last_nack;

    while(m_running){
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(m_sock.fd(), &rfds);
        timeval tv{0, 100000};
        if(select(m_sock.fd() + 1, &rfds, nullptr, nullptr, &tv) > 0){
            ssize_t n = recv(m_sock.fd(), buf, sizeof(buf), 0);
            if(n > 0) on_packet(buf, (size_t)n);
        }

        // Retry on timeout
        auto now = std::chrono::steady_clock::now();
        if(now - last_nack >= std::chrono::milliseconds(200)){
            retry_nacks();
            last_nack = now;
        }
        if(now - last_ack >= std::chrono::milliseconds(500)){
            broadcast_ack();
            last_ack = now;
        }
    }
}

} // namespace ss
