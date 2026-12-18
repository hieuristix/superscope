#pragma once
#include "network/socket.h"
#include "network/topology.h"
#include "network/types.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace ss {

// leader election protocol
struct Election {
    // send an opaque protocol message to a peer's tcp endpoint
    using SendFn          = std::function<void(const Endpoint&, const std::vector<uint8_t>&)>;

    // notify the local node once a leader has been elected
    using OnLeaderElected = std::function<void(NodeId)>;

    // initialize election protocol with built-in tcp transport
    Election(NodeId local_id, OnLeaderElected on_elected);

    // initialize election protocol with custom send callback (e.g. socketless unit tests)
    Election(NodeId local_id, SendFn send_fn, OnLeaderElected on_elected);

    // stop election listener thread and close socket
    ~Election();

    // bind tcp listener on tcp_port and start receive thread
    void start(uint16_t tcp_port);

    // return the port the election listener actually bound (0 before start)
    uint16_t bound_port() const;

    // stop receive loop and close listener socket
    void stop();

    // start a new leader election round
    void start_election();

    // clear in-progress state so a stalled election can be restarted
    void reset();

    // handle an incoming lcr election message
    void on_message_lcr(const std::vector<uint8_t>& payload);

    // update ring without restarting; returns true if the ring changed mid-election
    bool update_members(const std::vector<NodeInfo>& members);

    // update the protocol with the latest active swarm membership
    void on_membership_changed(const std::vector<NodeInfo>& members);

    // return true while an election round is currently running
    bool in_progress() const;

 private:
    // accept incoming tcp election messages and feed them into on_message_lcr
    void recv_loop();

    // send a framed election payload over tcp to dst
    void send_msg(const Endpoint& dst, const std::vector<uint8_t>& payload);

    // unique id of the local satellite
    NodeId m_local_id;

    // callback to transmit election messages to any peer
    SendFn m_send;

    // callback invoked when a leader is chosen
    OnLeaderElected m_on_elected;

    // ring overlay used to route election tokens clockwise
    RingTopology m_ring;

    // guards ring and election state shared by the server threads
    mutable std::mutex m_mtx;

    // true while an election is underway
    bool m_in_progress{false};

    // true after Candidate(local) won in this term
    bool m_announced{false};

    // listening tcp socket for incoming election messages
    Socket m_srv;

    // flag controlling recv_loop
    std::atomic<bool> m_running{false};

    // background thread running recv_loop
    std::thread m_thr;
};

} // namespace ss
