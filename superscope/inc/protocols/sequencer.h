#pragma once
#include "network/socket.h"
#include "network/types.h"
#include <atomic>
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
    // invoked for each missing sequence number detected in a gap
    using NackFn    = std::function<void(SeqNum)>;

    // invoked in strict sequence order as contiguous packets become ready
    using DeliverFn = std::function<void(SeqNum, const std::vector<uint8_t>&)>;

    // initialize queue expecting `first` as the next deliverable sequence number
    HoldBackQueue(SeqNum first, NackFn nack, DeliverFn deliver);

    // buffer an incoming packet, emit nacks for any gaps, and deliver ready packets
    void insert(SeqNum seq, std::vector<uint8_t> payload);

private:
    // deliver all contiguous buffered packets starting at m_expected
    void drain();

    // next sequence number expected for ordered delivery
    SeqNum m_expected;

    // callback fired when a missing sequence number is detected
    NackFn m_nack;

    // callback fired for each packet delivered in order
    DeliverFn m_deliver;

    // out-of-order packets keyed by sequence number
    std::unordered_map<SeqNum, std::vector<uint8_t>> m_buf;

    // guards concurrent inserts from network threads
    std::mutex m_mtx;
};

} // namespace ss
