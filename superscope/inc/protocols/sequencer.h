#pragma once
#include "network/socket.h"
#include "network/types.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ss {

// leader-side generator for total-order sequence numbers and logical timestamps
struct Sequencer {
    using SendFn = std::function<void(const std::vector<uint8_t>&)>;

    Sequencer(NodeId local_id);

    Sequencer(NodeId local_id, SendFn send_fn);

    ~Sequencer();

    void start(const std::string& mcast_group, uint16_t mcast_port);
    
    void stop();

    // stamp next seq & ts, saves in history,
    // multicasts CaptureCmd, returns the SeqNum
    SeqNum broadcast_capture();

    // multicast SeqSync with latest issued seq
    void broadcast_sync();

    // handle incoming RetransmitReq and SeqAck
    void on_packet(const uint8_t* data, size_t len);

    // adds new workers baseline latest_issued,
    // removes crashed workers and triggers any prunning
    void update_members(const std::vector<NodeId>& ids);

    // peek at the next sequence number to be issued
    SeqNum current_seq() const; 

    size_t history_size() const;

private:
    void recv_loop();

    void send_raw(const std::vector<uint8_t>& payload);

    void prune_history_locked();

    NodeId m_local_id;

    SendFn m_send;

    // next sequence number to stamp onto a multicast command
    SeqNum m_seq{1};

    // logical clock counter for synchronized captures
    LogicalTs m_ts{0};

    // Stored packages
    std::map<SeqNum, std::vector<uint8_t>> m_history;

    // Eack worker acks
    std::map<NodeId, SeqNum> m_worker_acks;

    // guards concurrent inserts from network threads
    mutable std::mutex m_mtx;

    // Multicast socket
    Socket m_sock;

    // Multicast address
    std::string m_ip_group;
    uint16_t m_ip_group_port{0};

    // flag controlling recv_loop
    std::atomic<bool> m_running{false};

    // background thread running recv_loop
    std::thread m_thr;
};

// worker-side reorder buffer that delivers multicast packets strictly in sequence order
struct HoldBackQueue {
    using SendFn = std::function<void(const std::vector<uint8_t>&)>;

    // invoked in strict sequence order as contiguous packets become ready
    using DeliverFn = std::function<void(SeqNum, const std::vector<uint8_t>&)>;

    // default transport: sends via send_raw
    HoldBackQueue(NodeId local_id, DeliverFn deliver);

    // custom transport
    HoldBackQueue(NodeId local_id, SendFn send_fn, DeliverFn deliver);

    ~HoldBackQueue();

    void start(const std::string& mcast_group, uint16_t mcast_port);

    void stop();

    // handle incoming CaptureCmd
    void on_packet(const uint8_t* data, size_t len);

    // reset state when the leader changes
    void on_leader_changed(NodeId leader_id);

    // send last received if synced
    void broadcast_ack();

    // resend RetransmitReq for gaps in [m_expected, m_highest_seen]
    void retry_nacks();

    // the next sequence number to deliver
    SeqNum expected_seq() const;

private:
    void recv_loop();

    void send_raw(const std::vector<uint8_t>& payload);

    // pop all contiguous buffered packets starting at m_expected
    std::vector<std::pair<SeqNum, std::vector<uint8_t>>> drain_locked();

    // build RetransmitReq packets for gaps in [m_expected, m_highest_seen]
    // skipping seqs requested within the last 200 ms
    std::vector<std::vector<uint8_t>> collect_nacks_locked();

    NodeId m_local_id;

    // current leader as announced by SeqSync
    NodeId m_leader_id{0};

    // true once a SeqSync from the leader has been applied
    bool m_synced{false};

    SeqNum m_expected{1};

    SeqNum m_highest_seen{0};

    SendFn m_send;

    // callback fired for each packet delivered in order
    DeliverFn m_deliver;

    // out-of-order packets keyed by sequence number
    std::unordered_map<SeqNum, std::vector<uint8_t>> m_buf;

    // last RetransmitReq time for every missing sequence number
    std::unordered_map<SeqNum, std::chrono::steady_clock::time_point> m_last_nack;

    // Guard mutex
    mutable std::mutex m_mtx;

    Socket m_sock;

    std::string m_ip_group;
    uint16_t m_ip_group_port{0};

    std::atomic<bool> m_running{false};

    std::thread m_thr;
};

} // namespace ss
