#include "server.h"
#include <chrono>
#include "logger.h"
#include "network/topology.h"
#include "protocols/discovery.h"
#include "protocols/election.h"
#include "protocols/failure.h"
#include "server/leader.h"
#include "server/worker.h"

namespace ss {

ServerNode::ServerNode(NodeId               id,
                       const Endpoint&      tcp,
                       const Endpoint&      hb,
                       const CameraFOV&     fov,
                       const OrbitalCoords& orbit,
                       uint16_t             disc_port)
    : m_id(id), m_tcp(tcp), m_hb(hb), m_fov(fov), m_orbit(orbit), m_disc_port(disc_port) {
    m_members[m_id] = NodeInfo{.id = m_id, .tcp = m_tcp, .hb = m_hb};

    m_fd = std::make_unique<FailureDetector>(
        m_id, m_hb, [this](const std::vector<NodeId>& dead) { on_fail(dead); });
    m_elec   = std::make_unique<Election>(m_id, [this](NodeId leader) { on_elected(leader); });
    m_worker = std::make_unique<WorkerCtx>(m_id, m_fov, m_orbit, kMulticastGroup, kMulticastPort, 0,
                                           [this](const Tile& t) {
                                               if (m_leader) m_leader->on_final_tile(t);
                                           });
}

ServerNode::~ServerNode() {
    stop();
}

void ServerNode::start() {
    m_running = true;
    transition(NodeState::Discovering);

    // bind every listener first so the os-assigned ports can be advertised
    m_fd->start();
    m_hb.port = m_fd->bound_port();

    m_worker->start();
    uint16_t tile_port = m_worker->tile_port();

    m_elec->start(0);
    m_tcp.port = m_elec->bound_port();

    {
        std::lock_guard<std::mutex> lk(m_members_mtx);
        m_members[m_id] = NodeInfo{.id = m_id, .tcp = m_tcp, .hb = m_hb, .tile_port = tile_port};
    }

    m_disc = std::make_unique<Discovery>(m_id, m_tcp, m_hb, m_disc_port, tile_port);
    m_disc->start([this](const NodeInfo& i, const Endpoint& ep) { on_joined(i, ep); },
                  [this](const std::vector<NodeInfo>& m) { on_view(m); },
                  [](NodeId, const Endpoint&) {},
                  [this](const Endpoint& requester) {
                      if (m_state == NodeState::Leader) {
                          uint16_t cp = m_client_port.load();
                          if (cp != 0) m_disc->reply_leader(requester, {m_tcp.ip, cp});
                      }
                  });
    sync_protocols();
    SS_SERVER_INFO(m_id, "joining swarm, broadcasting discovery join");
    m_disc->broadcast_join();
    m_boot_thr = std::thread(&ServerNode::bootstrap_loop, this);
}

void ServerNode::stop() {
    m_running = false;
    if (m_fd) m_fd->stop();
    if (m_boot_thr.joinable()) m_boot_thr.join();
    if (m_disc) m_disc->stop();
    if (m_elec) m_elec->stop();
    if (m_leader) m_leader->stop();
    if (m_worker) m_worker->stop();
}

bool ServerNode::add_member(const NodeInfo& info) {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    auto [it, inserted] = m_members.emplace(info.id, info);
    if (inserted) return true;
    // ports are per-process now, so a restarted node's join must refresh its endpoints
    NodeInfo& cur     = it->second;
    bool      changed = cur.tcp.ip != info.tcp.ip || cur.tcp.port != info.tcp.port ||
                   cur.hb.ip != info.hb.ip || cur.hb.port != info.hb.port ||
                   cur.tile_port != info.tile_port;
    if (changed) cur = info;
    return changed;
}

bool ServerNode::remove_member(const std::vector<NodeId>& ids) {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    bool removed = false;
    for (NodeId id: ids)
        removed |= (m_members.erase(id) > 0);
    return removed;
}

std::vector<NodeInfo> ServerNode::all_members() const {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    std::vector<NodeInfo>       out;
    out.reserve(m_members.size());
    for (const auto& [_, info] : m_members)
        out.push_back(info);
    return out;
}

std::vector<NodeId> ServerNode::all_ids() const {
    std::lock_guard<std::mutex> lk(m_members_mtx);
    std::vector<NodeId>         out;
    out.reserve(m_members.size());
    for (const auto& [id, _] : m_members)
        out.push_back(id);
    return out;
}

std::vector<NodeInfo> ServerNode::build_tree_view() const {
    BinaryTreeTopology tree(m_id);
    tree.build(m_id, all_members());
    return tree.all_members();
}

void ServerNode::sync_protocols() {
    std::vector<NodeInfo> members;
    std::vector<NodeId>   ids;
    std::vector<NodeInfo> tree;
    NodeId                lid = m_leader_id.load();
    {
        std::lock_guard<std::mutex> lk(m_members_mtx);
        members.reserve(m_members.size());
        ids.reserve(m_members.size());
        for (const auto& [id, info] : m_members) {
            ids.push_back(id);
            members.push_back(info);
        }
        if (m_state != NodeState::Leader && !m_tree_order.empty() && m_tree_order.front().id == lid)
            tree = m_tree_order;
    }
    if (m_elec && m_elec->update_members(members) && m_state == NodeState::Electing) {
        m_need_election = true;
    }
    if (m_fd) m_fd->update_peers(members);
    if (m_leader) m_leader->update_members(ids);
    if (m_worker) {
        if (m_state == NodeState::Leader) {
            BinaryTreeTopology bt(m_id);
            bt.build(m_id, members);
            tree = bt.all_members();
        }
        m_worker->update_topology(tree.empty() ? members : tree, lid);
    }
}

void ServerNode::bootstrap_loop() {
    int disc_ticks   = 0;
    int elect_ticks  = 0;
    int leader_ticks = 0;
    int idle_ticks   = 0;
    while (m_running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!m_running) break;
        NodeState st = m_state.load();
        if (st == NodeState::Discovering) {
            elect_ticks = 0;
            idle_ticks  = 0;
            if (++disc_ticks < 3) {
                SS_SERVER_INFO(m_id, "re-broadcasting discovery join ({}/3)", disc_ticks + 1);
                m_disc->broadcast_join();
            } else {
                SS_SERVER_INFO(m_id,
                               "discovery finished ({} satellite(s) known), starting election",
                               all_ids().size());
                transition(NodeState::Electing);
                m_elec->start_election();
            }
        } else if (st == NodeState::Electing) {
            idle_ticks = 0;
            if (m_need_election.exchange(false)) {
                SS_SERVER_INFO(m_id, "running coalesced election ({} satellite(s) known)",
                               all_ids().size());
                elect_ticks = 0;
                m_elec->reset();
                m_elec->start_election();
            } else if (++elect_ticks >= 4) {
                SS_SERVER_WARN(m_id, "election stalled, resetting and restarting election");
                elect_ticks = 0;
                m_elec->reset();
                m_elec->start_election();
            }
        } else if (st == NodeState::Leader) {
            elect_ticks = 0;
            auto ids    = all_ids();
            if (!ids.empty() && ids.back() > m_id) {
                SS_SERVER_INFO(m_id, "discovered higher sat-{}, triggering re-election",
                               ids.back());
                transition(NodeState::Electing);
                m_elec->reset();
                m_elec->start_election();
            } else {
                if (++leader_ticks >= 4) {
                    leader_ticks = 0;
                    m_disc->broadcast_view(build_tree_view());
                }
                if (++idle_ticks >= 10) {
                    idle_ticks = 0;
                    SS_SERVER_INFO(m_id, "LEADER healthy & idle (peers={}, {}:{})", ids.size(),
                                   m_tcp.ip, m_client_port.load());
                }
            }
        } else if (st == NodeState::Worker) {
            elect_ticks = 0;
            if (++idle_ticks >= 10) {
                idle_ticks = 0;
                SS_SERVER_INFO(m_id, "WORKER healthy & idle (leader={}, peers={})",
                               m_leader_id.load(), all_ids().size());
            }
        } else {
            elect_ticks = 0;
            idle_ticks  = 0;
        }
    }
}

void ServerNode::transition(NodeState s) {
    m_state = s;
}

void ServerNode::become_leader() {
    if (m_leader) {
        transition(NodeState::Leader);
        m_leader->update_members(all_ids());
        auto tree = build_tree_view();
        m_worker->update_topology(tree, m_id);
        m_disc->broadcast_view(tree);
        return;
    }
    transition(NodeState::Leader);
    m_leader      = std::make_unique<LeaderCtx>(m_id, 0, kMulticastGroup, kMulticastPort);
    m_client_port = m_leader->client_port();
    m_leader->update_members(all_ids());
    m_leader->start();

    auto tree = build_tree_view();
    m_worker->update_topology(tree, m_id);
    m_disc->broadcast_view(tree);
    SS_SERVER_INFO(m_id, "became LEADER ({}:{})", m_tcp.ip, m_client_port.load());
}

void ServerNode::become_worker(NodeId leader_id) {
    bool was_worker = (m_state == NodeState::Worker);
    if (m_leader) {
        m_leader->stop();
        m_leader.reset();
    }
    m_client_port = 0;
    transition(NodeState::Worker);
    m_worker->update_topology(all_members(), leader_id);
    if (was_worker) {
        SS_SERVER_INFO(m_id, "stayed WORKER (leader={})", leader_id);
    } else {
        SS_SERVER_INFO(m_id, "became WORKER ({}, leader={})", m_tcp.ip, leader_id);
    }
}

void ServerNode::on_joined(const NodeInfo& info, const Endpoint&) {
    if (add_member(info)) {
        SS_SERVER_INFO(m_id, "discovered sat-{} ({}:{}, hb={}:{})", info.id, info.tcp.ip,
                       info.tcp.port, info.hb.ip, info.hb.port);
        sync_protocols();
        auto view = (m_state == NodeState::Leader) ? build_tree_view() : all_members();
        m_disc->broadcast_view(view);
    } else if (m_state == NodeState::Leader) {
        m_disc->broadcast_view(build_tree_view());
    }
}

void ServerNode::on_view(const std::vector<NodeInfo>& members) {
    bool added = false;
    for (const auto& m : members)
        added |= add_member(m);
    if (!members.empty() && members.front().id == m_leader_id.load() &&
        m_state == NodeState::Worker) {
        {
            std::lock_guard<std::mutex> lk(m_members_mtx);
            m_tree_order = members;
        }
        if (!added) m_worker->update_topology(members, m_leader_id.load());
    }
    if (added) {
        SS_SERVER_INFO(m_id, "updated swarm view ({} satellite(s) known)", all_ids().size());
        sync_protocols();
        if (m_state == NodeState::Leader) m_disc->broadcast_view(build_tree_view());
    }
}

void ServerNode::on_fail(const std::vector<NodeId>& dead) {
    if (!m_running || dead.empty()) return;

    NodeId lid        = m_leader_id.load();
    bool   hit_leader = (lid == 0);
    for (NodeId id : dead) {
        SS_SERVER_WARN(m_id, "no heartbeat from sat-{}, marking failed", id);
        if (id == lid) hit_leader = true;
    }
    bool leader_dead = (m_state.load() != NodeState::Discovering) && hit_leader;

    remove_member(dead);
    if (leader_dead) {
        transition(NodeState::Electing);
        m_need_election = true;
    }
    sync_protocols();

    if (leader_dead) {
        SS_SERVER_INFO(m_id, "leader sat-{} unresponsive, scheduling re-election", lid);
    } else if (m_state == NodeState::Leader) {
        m_disc->broadcast_view(build_tree_view());
    }
}

void ServerNode::on_elected(NodeId leader) {
    m_need_election = false;
    m_leader_id     = leader;
    if (leader == m_id)
        become_leader();
    else
        become_worker(leader);
}

}  // namespace ss
