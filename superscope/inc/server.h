#pragma once
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "network/types.h"

namespace ss {

struct Discovery;
struct FailureDetector;
struct Election;
struct LeaderCtx;
struct WorkerCtx;

// top-level satellite node coordinating discovery, election, failure detection, and roles
struct ServerNode {
    // initialize node identity, discovery, failure detector, and election
    ServerNode(NodeId id, const Endpoint& tcp, const Endpoint& hb,
               const CameraFOV& fov, const OrbitalCoords& orbit,
               uint16_t disc_port);

    // stop all subsystems and join threads
    ~ServerNode();

    // bind protocol listeners, broadcast join, and start runtime loops
    void start();

    // shut down all threads, roles, and sockets
    void stop();

    // return the current lifecycle state of this node
    NodeState state() const { return m_state.load(); }

    // return the local tcp endpoint actually bound (valid after start)
    const Endpoint& tcp_endpoint() const { return m_tcp; }

    // return the local heartbeat endpoint actually bound (valid after start)
    const Endpoint& hb_endpoint() const { return m_hb; }

 private:
    // transition the lifecycle state of this node
    void transition(NodeState s);

    // promote this node to leader and start LeaderCtx
    void become_leader();

    // demote to worker (stopping LeaderCtx if active) and update aggregation topology
    void become_worker(NodeId leader_id);

    // handle a newly joined satellite and broadcast the updated swarm view
    void on_joined(const NodeInfo& info, const Endpoint& reply_ep);

    // merge an incoming swarm view and notify protocols of membership changes
    void on_view(const std::vector<NodeInfo>& members);

    // remove failed nodes from topology and trigger re-election
    void on_fail(const std::vector<NodeId>& dead);

    // switch into leader or worker role once an election finishes
    void on_elected(NodeId leader);

    // insert or refresh a member in m_members; return true if new or changed
    bool add_member(const NodeInfo& info);

    // remove all members from m_members by id
    bool remove_member(const std::vector<NodeId>& id);

    // return sorted snapshot of all known members
    std::vector<NodeInfo> all_members() const;

    // return sorted snapshot of all known member ids
    std::vector<NodeId> all_ids() const;

    // build balanced binary tree order rooted at this leader
    std::vector<NodeInfo> build_tree_view() const;

    // notify election, failure detector, leader, and worker of current membership
    void sync_protocols();

    // periodically retry discovery join or broadcast leader view
    void bootstrap_loop();

    // a unique id given by the launcher
    NodeId m_id;

    // local tcp and heartbeat endpoints
    Endpoint m_tcp, m_hb;

    // camera field of view parameters
    CameraFOV m_fov;

    // the physical location of the satellite
    OrbitalCoords m_orbit;

    // current lifecycle state of this node
    std::atomic<NodeState> m_state{NodeState::Booting};

    // id of the currently elected leader (0 if unknown)
    std::atomic<NodeId> m_leader_id{0};

    // active swarm membership table keyed by node id
    std::map<NodeId, NodeInfo> m_members;

    // latest leader-broadcast balanced tree order
    std::vector<NodeInfo> m_tree_order;

    // guards concurrent access to m_members and m_tree_order
    mutable std::mutex m_members_mtx;

    // udp discovery protocol handler
    std::unique_ptr<Discovery> m_disc;

    // udp port used for discovery traffic
    uint16_t m_disc_port;

    // tcp port of the active leader's client listener (0 when not leader)
    std::atomic<uint16_t> m_client_port{0};

    // failure detector
    std::unique_ptr<FailureDetector> m_fd;

    // leader election protocol
    std::unique_ptr<Election> m_elec;

    // leader role context (active only when state is Leader)
    std::unique_ptr<LeaderCtx> m_leader;

    // capture and aggregation pipeline (runs on every satellite, including leader)
    std::unique_ptr<WorkerCtx> m_worker;

    // flag controlling node background loops
    std::atomic<bool> m_running{false};

    // background thread for bootstrap and recovery ticks
    std::thread m_boot_thr;

    // coalesces membership/failover election triggers onto bootstrap_loop's 500ms tick
    std::atomic<bool> m_need_election{false};
};

}  // namespace ss
