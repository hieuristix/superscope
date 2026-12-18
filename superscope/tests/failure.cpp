#include "protocols/election.h"
#include "protocols/failure.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace ss;
using namespace std::chrono_literals;

namespace {

NodeInfo make_node(NodeId id) {
    return {
        .id  = id,
        .tcp = {"127.0.0.1", static_cast<uint16_t>(10000 + id)},
        .hb  = {"127.0.0.1", static_cast<uint16_t>(11000 + id)},
    };
}

// Deterministic harness mirroring ServerNode::on_fail / on_elected / sync_protocols
// with real Election instances and controllable message delivery order.
struct FailoverCluster {
    struct Node {
        NodeId                  id{0};
        NodeState               state{NodeState::Booting};
        NodeId                  leader_id{0};
        std::map<NodeId, NodeInfo> members;
        std::unique_ptr<Election>  elec;

        int became_leader_calls{0};
        int view_broadcasts{0};
    };

    std::unordered_map<NodeId, Node>                    nodes;
    std::deque<std::pair<NodeId, std::vector<uint8_t>>> queue;

    void init(const std::vector<NodeId>& ids, NodeId initial_leader = 0) {
        nodes.clear();
        queue.clear();

        std::vector<NodeInfo> all;
        for (NodeId id : ids) all.push_back(make_node(id));

        for (NodeId id : ids) {
            auto& n     = nodes[id];
            n.id        = id;
            n.leader_id = initial_leader;
            n.state     = (initial_leader == 0)
                              ? NodeState::Electing
                              : (id == initial_leader ? NodeState::Leader : NodeState::Worker);
            for (const auto& info : all) n.members[info.id] = info;

            n.elec = std::make_unique<Election>(
                id,
                [this](const Endpoint& dst, const std::vector<uint8_t>& msg) {
                    queue.push_back({static_cast<NodeId>(dst.port - 10000), msg});
                },
                [this, id](NodeId leader) { on_elected(id, leader); });
            n.elec->on_membership_changed(all);
        }
    }

    std::vector<NodeInfo> members_of(NodeId id) const {
        const auto&           n = nodes.at(id);
        std::vector<NodeInfo> out;
        out.reserve(n.members.size());
        for (const auto& [_, info] : n.members) out.push_back(info);
        return out;
    }

    void on_elected(NodeId id, NodeId leader) {
        auto& n     = nodes.at(id);
        n.leader_id = leader;
        if (leader == id) {
            n.state = NodeState::Leader;
            ++n.became_leader_calls;
        } else {
            n.state = NodeState::Worker;
        }
    }

    void on_fail(NodeId self, NodeId dead) {
        auto&  n           = nodes.at(self);
        NodeId lid         = n.leader_id;
        bool   leader_dead = (dead == lid || lid == 0);
        n.members.erase(dead);
        if (leader_dead) n.state = NodeState::Electing;
        n.elec->on_membership_changed(members_of(self));

        if (leader_dead && n.state == NodeState::Electing) {
            n.elec->start_election();
        } else if (!leader_dead && n.state == NodeState::Leader) {
            ++n.view_broadcasts;
        }
    }

    void crash(NodeId dead) { nodes.erase(dead); }

    bool deliver_one() {
        while (!queue.empty()) {
            auto [to, msg] = std::move(queue.front());
            queue.pop_front();
            auto it = nodes.find(to);
            if (it == nodes.end()) continue; // drop messages to crashed nodes
            it->second.elec->on_message_lcr(msg);
            return true;
        }
        return false;
    }

    void drain() {
        while (deliver_one()) {}
    }
};

// Case 1: Worker crashes while cluster is steady -> no election, leader broadcasts view.
void test_case1_worker_crash_steady() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/3);
    c.crash(1);

    c.on_fail(3, 1);
    c.on_fail(2, 1);

    assert(c.queue.empty());
    assert(c.nodes[3].state == NodeState::Leader);
    assert(c.nodes[3].leader_id == 3);
    assert(c.nodes[3].view_broadcasts == 1);
    assert(!c.nodes[3].elec->in_progress());

    assert(c.nodes[2].state == NodeState::Worker);
    assert(c.nodes[2].leader_id == 3);
    assert(!c.nodes[2].elec->in_progress());
    std::cout << "PASS: Case 1 - Worker crash while steady (no election)\n";
}

// Case 2: Leader 3 crashes while steady -> Node 1 times out first -> Node 2 wins.
void test_case2_leader_crash_steady() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/3);
    c.crash(3);

    c.on_fail(1, 3);
    assert(c.nodes[1].state == NodeState::Electing);
    assert(c.nodes[1].elec->in_progress());

    c.on_fail(2, 3);
    c.drain();

    assert(c.nodes[2].state == NodeState::Leader);
    assert(c.nodes[2].leader_id == 2);
    assert(c.nodes[2].became_leader_calls == 1);
    assert(!c.nodes[2].elec->in_progress());

    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 2);
    assert(!c.nodes[1].elec->in_progress());
    std::cout << "PASS: Case 2 - Leader crash while steady\n";
}

// Case 3: Leader 3 crashes -> Node 2 times out first and sends Candidate to Node 1
// (setting Node 1's m_in_progress = true) -> then Node 1 times out 3.
void test_case3_leader_crash_peer_started_first() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/3);
    c.crash(3);

    c.on_fail(2, 3);
    assert(c.deliver_one()); // Node 1 receives Candidate(2) before its own timeout
    assert(c.nodes[1].elec->in_progress());

    c.on_fail(1, 3);
    c.drain();

    assert(c.nodes[2].state == NodeState::Leader);
    assert(c.nodes[2].leader_id == 2);
    assert(c.nodes[2].became_leader_calls == 1);
    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 2);
    std::cout << "PASS: Case 3 - Leader crash after peer already started election\n";
}

// Case 4: Leader 3 crashes -> Node 2 times out first and finishes electing 2
// before Node 1's timeout for 3 fires -> Node 1 does not trigger a second election.
void test_case4_leader_crash_election_already_finished() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/3);
    c.crash(3);

    c.on_fail(2, 3);
    c.drain(); // 2 -> 1 -> 2 completes while 1 still has 3 in its ring

    assert(c.nodes[2].state == NodeState::Leader);
    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 2);

    c.on_fail(1, 3); // late timeout on Node 1
    assert(c.queue.empty());
    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 2);
    assert(!c.nodes[1].elec->in_progress());
    std::cout << "PASS: Case 4 - Late leader timeout after election already finished\n";
}

// Case 5: Worker 2 crashes during initial startup election (leader_id == 0, m_in_progress == true).
void test_case5_worker_crash_during_startup_election() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/0);
    c.nodes[1].elec->start_election();
    c.nodes[3].elec->start_election();
    assert(c.nodes[1].elec->in_progress());
    assert(c.nodes[3].elec->in_progress());

    c.crash(2);
    c.on_fail(1, 2);
    c.on_fail(3, 2);
    c.drain();

    assert(c.nodes[3].state == NodeState::Leader);
    assert(c.nodes[3].leader_id == 3);
    assert(c.nodes[3].became_leader_calls >= 1); // in-flight Candidate(3) from before crash may also complete
    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 3);
    std::cout << "PASS: Case 5 - Worker crash during startup election\n";
}

// Case 6: Cascading crash leaving Node 1 as the lone survivor mid-election.
// Verifies Node 1 becomes Leader synchronously exactly once (no duplicate start_election).
void test_case6_cascading_crash_lone_survivor() {
    // 6a: Leader 3 crashed, then 2 crashes mid-election (lid == 3).
    {
        FailoverCluster c;
        c.init({1, 2, 3}, /*initial_leader=*/3);
        c.crash(3);
        c.on_fail(1, 3);
        assert(c.nodes[1].elec->in_progress());

        c.crash(2);
        c.on_fail(1, 2);

        assert(c.nodes[1].state == NodeState::Leader);
        assert(c.nodes[1].leader_id == 1);
        assert(c.nodes[1].became_leader_calls == 1);
        assert(!c.nodes[1].elec->in_progress());
    }

    // 6b: Startup election (lid == 0), 3 and 2 crash leaving 1 alone.
    {
        FailoverCluster c;
        c.init({1, 2, 3}, /*initial_leader=*/0);
        c.nodes[1].elec->start_election();
        c.crash(3);
        c.on_fail(1, 3);
        assert(c.nodes[1].elec->in_progress());

        c.crash(2);
        c.on_fail(1, 2);

        assert(c.nodes[1].state == NodeState::Leader);
        assert(c.nodes[1].leader_id == 1);
        assert(c.nodes[1].became_leader_calls == 1);
        assert(!c.nodes[1].elec->in_progress());
    }

    std::cout << "PASS: Case 6 - Cascading crash to lone survivor (single become_leader)\n";
}

// Case 7: Leader announcement lost mid-ring -> the winner must accept a lower-id
// Candidate retry and re-announce instead of wedging every future election.
void test_case7_lost_leader_message_recovery() {
    FailoverCluster c;
    c.init({1, 2, 3}, /*initial_leader=*/3);
    c.crash(3);

    c.on_fail(2, 3);
    c.on_fail(1, 3);

    // Run until node 2 wins; its Leader(2) message is now queued for node 1.
    while (c.nodes[2].became_leader_calls == 0) assert(c.deliver_one());
    c.queue.clear(); // simulate the Leader lap being lost on the wire

    // Node 1's bootstrap stall timer restarts its election.
    c.nodes[1].elec->reset();
    c.nodes[1].elec->start_election();
    c.drain();

    assert(c.nodes[2].state == NodeState::Leader);
    assert(c.nodes[2].became_leader_calls == 1); // no duplicate on_elected
    assert(c.nodes[1].state == NodeState::Worker);
    assert(c.nodes[1].leader_id == 2);
    assert(c.queue.empty());
    std::cout << "PASS: Case 7 - Lost Leader message recovered without duplicate election\n";
}

int test_heartbeat_detector() {
    std::atomic<int>    failures{0};
    std::atomic<NodeId> failed_id{0};

    NodeInfo node1{};
    node1.id = 1;
    node1.hb = {"127.0.0.1", 19101};

    NodeInfo node2{};
    node2.id = 2;
    node2.hb = {"127.0.0.1", 19102};

    FailureDetector detector1(node1.id, node1.hb, [&](const std::vector<NodeId>& dead) {
        for (NodeId id : dead) {
            failed_id = id;
            ++failures;
        }
    });

    FailureDetector detector2(node2.id, node2.hb, [](const std::vector<NodeId>&) {});

    detector1.update_peers({node1, node2});
    detector2.update_peers({node1, node2});

    detector1.start();
    detector2.start();

    // Verify that healthy peers remain alive.
    std::this_thread::sleep_for(3s);

    if (!detector1.is_alive(2) || !detector2.is_alive(1) || failures.load() != 0) {
        std::cerr << "FAIL: Healthy peer detection\n";
        return 1;
    }

    std::cout << "PASS: Healthy peers remain alive\n";

    // Simulate heartbeat loss from node 2.
    detector2.stop();

    auto deadline = std::chrono::steady_clock::now() + 4s;
    while (failures.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(50ms);
    }

    if (detector1.is_alive(2) || failures.load() != 1 || failed_id.load() != 2) {
        std::cerr << "FAIL: Crash detection\n";
        return 1;
    }

    std::cout << "PASS: Failed peer detected\n";

    // Ensure the failure callback is not repeated.
    std::this_thread::sleep_for(2s);

    if (failures.load() != 1) {
        std::cerr << "FAIL: Duplicate failure callback\n";
        return 1;
    }

    std::cout << "PASS: No duplicate failure callback\n";

    detector1.stop();
    return 0;
}

} // namespace

int main() {
    test_case1_worker_crash_steady();
    test_case2_leader_crash_steady();
    test_case3_leader_crash_peer_started_first();
    test_case4_leader_crash_election_already_finished();
    test_case5_worker_crash_during_startup_election();
    test_case6_cascading_crash_lone_survivor();
    test_case7_lost_leader_message_recovery();

    if (test_heartbeat_detector() != 0) return 1;

    std::cout << "All failure detector tests passed\n";
    return 0;
}
