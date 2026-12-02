#include "protocols/sequencer.h"
#include <cassert>
#include <deque>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <vector>

using namespace ss;

using Packet = std::vector<uint8_t>;

static void feed(HoldBackQueue& worker, const Packet& pkt) {
    worker.on_packet(pkt.data(), pkt.size());
}

// in-memory bus: leader packets wait in from_leader, worker replies in from_workers
struct TestBus {
    Sequencer seq;
    std::unordered_map<NodeId, std::unique_ptr<HoldBackQueue>> workers;
    std::unordered_map<NodeId, std::vector<SeqNum>> delivered;
    std::deque<Packet> from_leader;
    std::deque<Packet> from_workers;

    explicit TestBus(NodeId leader)
        : seq(leader, [this](const Packet& p) { from_leader.push_back(p); }) {}

    HoldBackQueue& add(NodeId id) {
        auto worker = std::make_unique<HoldBackQueue>(
            id,
            [this](const Packet& p) { from_workers.push_back(p); },
            [this, id](SeqNum s, const Packet&) { delivered[id].push_back(s); });
        HoldBackQueue& ref = *worker;
        workers[id] = std::move(worker);
        return ref;
    }

    Packet take_leader() {
        assert(!from_leader.empty());
        Packet pkt = std::move(from_leader.front());
        from_leader.pop_front();
        return pkt;
    }

    // forward until both queues are empty
    void pump() {
        while (!from_leader.empty() || !from_workers.empty()) {
            while (!from_leader.empty()) {
                Packet pkt = take_leader();
                for (auto& [id, worker] : workers) feed(*worker, pkt);
            }
            while (!from_workers.empty()) {
                Packet pkt = std::move(from_workers.front());
                from_workers.pop_front();
                seq.on_packet(pkt.data(), pkt.size());
            }
        }
    }
};

int main() {
    // 1. in-order delivery, no NACKs
    {
        TestBus bus(1);
        bus.add(10);
        bus.add(20);
        assert(bus.seq.broadcast_capture() == 1);
        assert(bus.seq.broadcast_capture() == 2);
        assert(bus.seq.broadcast_capture() == 3);
        bus.pump();
        for (NodeId id : {10u, 20u}) {
            assert((bus.delivered[id] == std::vector<SeqNum>{1, 2, 3}));
        }
        assert(bus.from_workers.empty());
    }

    // 2. total order despite different arrival orders
    {
        TestBus bus(1);
        auto& a = bus.add(10);
        auto& b = bus.add(20);
        Packet p1, p2, p3;
        bus.seq.broadcast_capture(); p1 = bus.take_leader();
        bus.seq.broadcast_capture(); p2 = bus.take_leader();
        bus.seq.broadcast_capture(); p3 = bus.take_leader();

        feed(a, p3); feed(a, p1); feed(a, p2);
        feed(b, p2); feed(b, p3); feed(b, p1);

        assert((bus.delivered[10] == std::vector<SeqNum>{1, 2, 3}));
        assert((bus.delivered[20] == std::vector<SeqNum>{1, 2, 3}));
    }

    // 3. duplicates are delivered exactly once
    {
        TestBus bus(1);
        auto& a = bus.add(10);
        bus.seq.broadcast_capture();
        Packet p1 = bus.take_leader();
        bus.seq.broadcast_capture();
        Packet p2 = bus.take_leader();

        feed(a, p1); feed(a, p1);
        feed(a, p2); feed(a, p2);

        assert((bus.delivered[10] == std::vector<SeqNum>{1, 2}));
    }

    // 4. packet loss recovered by NACK + leader retransmit
    {
        TestBus bus(1);
        auto& a = bus.add(10);
        bus.seq.broadcast_capture();
        Packet p1 = bus.take_leader();
        bus.seq.broadcast_capture();
        Packet p2 = bus.take_leader();
        bus.seq.broadcast_capture();
        Packet p3 = bus.take_leader();

        feed(a, p1);
        feed(a, p3); // drop p2
        assert((bus.delivered[10] == std::vector<SeqNum>{1}));
        assert(bus.from_workers.size() == 1); // NACK for seq 2

        bus.pump();
        assert((bus.delivered[10] == std::vector<SeqNum>{1, 2, 3}));
    }

    // 5. tail loss detected by the leader's next SeqSync
    {
        TestBus bus(1);
        auto& a = bus.add(10);
        bus.seq.broadcast_sync(); // SeqSync(0)
        bus.pump();
        assert(a.expected_seq() == 1);

        bus.seq.broadcast_capture(); // seq 1, dropped
        bus.take_leader();
        assert(bus.delivered[10].empty());

        bus.seq.broadcast_sync(); // SeqSync(1) exposes the gap
        bus.pump();
        assert((bus.delivered[10] == std::vector<SeqNum>{1}));
    }

    // 6. ACK pruning and crash pruning
    {
        TestBus bus(1);
        bus.seq.update_members({1, 10, 20});
        auto& a = bus.add(10);
        auto& b = bus.add(20);
        bus.seq.broadcast_capture();
        Packet p1 = bus.take_leader();
        bus.seq.broadcast_capture();
        Packet p2 = bus.take_leader();
        bus.seq.broadcast_capture();
        Packet p3 = bus.take_leader();

        feed(a, p1); feed(a, p2); feed(a, p3);
        feed(b, p1); // worker 20 lags behind
        assert((bus.delivered[10] == std::vector<SeqNum>{1, 2, 3}));
        assert((bus.delivered[20] == std::vector<SeqNum>{1}));

        a.broadcast_ack(); // ack 3
        b.broadcast_ack(); // ack 1
        bus.pump();
        assert(bus.seq.history_size() == 2); // seq 1 pruned, 2 and 3 kept

        bus.seq.update_members({1, 10}); // worker 20 crashed
        assert(bus.seq.history_size() == 0);
    }

    // 7. late joiner adopts the leader baseline instead of stalling
    {
        TestBus bus(1);
        assert(bus.seq.broadcast_capture() == 1);
        assert(bus.seq.broadcast_capture() == 2);
        assert(bus.seq.broadcast_capture() == 3);
        bus.from_leader.clear(); // nobody was listening for 1..3

        auto& c = bus.add(30);
        bus.seq.broadcast_sync(); // SeqSync(3)
        bus.pump();
        assert(c.expected_seq() == 4);

        assert(bus.seq.broadcast_capture() == 4);
        bus.pump();
        assert((bus.delivered[30] == std::vector<SeqNum>{4}));
    }

    // 8. leader failover restarts sequencing and rejects stale packets
    {
        std::vector<SeqNum> got;
        std::deque<Packet> old_q, new_q;
        Sequencer old_leader(10, [&](const Packet& p) { old_q.push_back(p); });
        Sequencer new_leader(5, [&](const Packet& p) { new_q.push_back(p); });
        HoldBackQueue worker(7, [](const Packet&) {},
                                [&](SeqNum s, const Packet&) { got.push_back(s); });

        auto drain = [&](std::deque<Packet>& q) {
            while (!q.empty()) {
                Packet pkt = std::move(q.front());
                q.pop_front();
                feed(worker, pkt);
            }
        };

        old_leader.broadcast_capture();
        old_leader.broadcast_capture();
        drain(old_q);
        assert((got == std::vector<SeqNum>{1, 2}));

        worker.on_leader_changed(5);
        new_leader.broadcast_capture(); // new leader starts again at seq 1
        drain(new_q);
        assert((got == std::vector<SeqNum>{1, 2, 1}));

        old_leader.broadcast_capture(); // stale packet from old leader
        drain(old_q);
        assert((got == std::vector<SeqNum>{1, 2, 1}));
    }

    // 8. leader is also a worker: its own multicast must be delivered,
    // so HoldBackQueue must not filter packets by sender_id == local_id
    {
        TestBus bus(1);
        auto& self = bus.add(1);
        assert(bus.seq.broadcast_capture() == 1);
        assert(bus.seq.broadcast_capture() == 2);
        bus.pump();
        assert((bus.delivered[1] == std::vector<SeqNum>{1, 2}));
        assert(self.expected_seq() == 3);
    }

    std::cout << "sequencer tests passed\n";
}
