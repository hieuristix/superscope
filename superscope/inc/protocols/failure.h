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
    // invoked for all peers confirmed dead in a check pass
    using OnNodeFailed = std::function<void(const std::vector<NodeId>&)>;

    // initialize failure detector with local id, bind endpoint, and failure callback
    FailureDetector(NodeId local_id, const Endpoint& bind_ep, OnNodeFailed on_fail);

    // stop monitoring and release resources
    ~FailureDetector();

    // start background liveness monitoring
    void start();

    // return the port the heartbeat listener actually bound (0 before start)
    uint16_t bound_port() const { return m_socket.local_port(); }

    // stop background liveness monitoring
    void stop();

    // update the set of peers to monitor
    void update_peers(const std::vector<NodeInfo>& peers);

    // return true if the given node is currently considered alive
    bool is_alive(NodeId id) const;

private:
    using Clock = std::chrono::steady_clock;

    struct PeerState {
        Endpoint hb;
        Clock::time_point last_seen;
        bool failed{false};
    };

    // run periodic heartbeat send, receive, and timeout checks
    void monitor_loop();

    // send a heartbeat datagram to every active peer
    void send_heartbeats();

    // drain incoming heartbeat packets and refresh peer timestamps
    void receive_heartbeats();

    // mark timed-out peers as failed and invoke the failure callback
    void check_failures();

    // unique id of the local satellite
    NodeId m_local_id;

    // local endpoint for liveness traffic
    Endpoint m_bind_ep;

    // callback invoked when a peer fails
    OnNodeFailed m_on_fail;

    // pre-encoded heartbeat packet reused on every send
    std::vector<uint8_t> m_hb_pkt;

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
