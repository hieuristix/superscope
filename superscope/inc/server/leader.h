#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "network/messages.h"
#include "network/socket.h"
#include "network/types.h"
#include "protocols/aggregation.h"
#include "protocols/sequencer.h"

namespace ss {

// active leader state: handles client sessions, job queue, and capture sequencing
struct LeaderCtx {
    // bind client tcp server and multicast sender for the elected leader
    LeaderCtx(NodeId id, uint16_t client_port,
              const std::string& mcast_group, uint16_t mcast_port);

    // stop accepting clients and close sockets
    ~LeaderCtx();

    // start the client tcp accept loop thread
    void start();

    // return the port the client listener bound (0 if unavailable)
    uint16_t client_port() const { return m_srv_sock.local_port(); }

    // shut down client listener and wake any queued jobs
    void stop();

    // update active swarm member ids for client swarm queries
    void update_members(const std::vector<NodeId>& ids);

    // stamp and multicast a new capture command to all workers, returns its seq
    SeqNum issue_capture();

    // store a completed tile received from aggregation
    void on_final_tile(const Tile& t);

 private:
    // accept incoming client tcp connections and spawn a handler per client
    void accept_loop();

    // serve one client request (queue query, swarm query, or capture job)
    void handle_client(int fd);

    // compute a client's 1-based position and total length in the job queue
    QueueStatusPayload queue_status(NodeId client_id);

    // unique id of the leader satellite
    NodeId m_id;

    // multicast group ip for capture commands
    std::string m_mcast_group;

    // multicast udp port for capture commands
    uint16_t m_mcast_port;

    // latest snapshot of active member ids for swarm size queries
    std::vector<NodeId> m_member_ids;

    // guards concurrent access to m_member_ids
    std::mutex m_members_mtx;

    // sequence number and logical clock generator
    Sequencer m_seq;

    // listening tcp socket for incoming client connections
    Socket m_srv_sock;

    // completed panorama tiles keyed by capture sequence number
    std::unordered_map<SeqNum, Tile> m_tiles;

    // guards concurrent access to m_tiles
    std::mutex m_tiles_mtx;

    // wakes waiting client thread as soon as its final tile arrives
    std::condition_variable m_tiles_cv;

    // fifo queue of client ids waiting for capture jobs
    std::deque<NodeId> m_job_queue;

    // guards concurrent access to m_job_queue
    std::mutex m_queue_mtx;

    // wakes waiting client threads when the front of m_job_queue changes
    std::condition_variable m_queue_cv;

    // flag controlling the accept loop and active handlers
    std::atomic<bool> m_running{false};

    // background thread running accept_loop
    std::thread m_accept_thr;
};

}  // namespace ss
