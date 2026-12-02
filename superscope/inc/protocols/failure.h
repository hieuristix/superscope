#pragma once
#include "network/types.h"
#include "network/socket.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ss {

// crash failure detector
struct FailureDetector {
    // invoked when a peer is suspected or confirmed dead
    using OnNodeFailed = std::function<void(NodeId)>;

    // initialize failure detector with local id, bind endpoint, and failure callback
    FailureDetector(NodeId local_id, const Endpoint& bind_ep, OnNodeFailed on_fail);

    // stop monitoring and release resources
    ~FailureDetector();

    // start background liveness monitoring
    void start();

    // stop background liveness monitoring
    void stop();

    // update the set of peers to monitor
    void update_peers(const std::vector<NodeInfo>& peers);

    // return true if the given node is currently considered alive
    bool is_alive(NodeId id) const;

private:
    // unique id of the local satellite
    NodeId m_local_id;
    using Clock = std::chrono::steady_clock;

    struct PeerState {
        NodeInfo info;
        Clock::time_point last_seen;
        bool failed{false};
    };

    void monitor_loop();
    void send_heartbeats();
    void receive_heartbeats();
    void check_failures();
    // local endpoint for liveness traffic
    Endpoint m_bind_ep;

    // callback invoked when a peer fails
    OnNodeFailed m_on_fail;

    // heartbeat communication socket
    Socket m_socket;

    // background monitoring
    std::atomic<bool> m_running{false};
    std::thread m_thread;

    // peer liveness information
    std::unordered_map<NodeId, PeerState> m_peers;

    // protect concurrent access to peer state
    mutable std::mutex m_mtx;
};

} // namespace ss
