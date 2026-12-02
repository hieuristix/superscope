#pragma once
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "imaging.h"
#include "network/socket.h"
#include "network/types.h"
#include "protocols/aggregation.h"
#include "protocols/sequencer.h"

namespace ss {

// active capture and aggregation pipeline running on every satellite
struct WorkerCtx {
    // initialize multicast listener, sensor, hold-back queue, and aggregator
    WorkerCtx(NodeId id, const CameraFOV& fov, const OrbitalCoords& orbit,
              const std::string& mcast_group, uint16_t mcast_port,
              uint16_t tile_recv_port,
              Aggregator::OnResultReady on_result = nullptr);

    // stop background threads and close sockets
    ~WorkerCtx();

    // launch multicast capture loop and aggregator tile listener
    void start();

    // stop and join multicast capture loop and aggregator tile listener
    void stop();

    // forward updated swarm membership and leader id to the aggregator
    void update_topology(const std::vector<NodeInfo>& members, NodeId leader_id);

 private:
    // listen for multicast capture commands and feed them into m_hbq
    void mcast_loop();

    // trigger local sensor capture when m_hbq delivers a command in order
    void on_capture(SeqNum seq, const std::vector<uint8_t>& payload);

    // a unique id given by the launcher
    NodeId m_id;

    // the physical location of the satellite
    OrbitalCoords m_orbit;

    // multicast group ip for capture commands
    std::string m_mcast_group;

    // multicast udp port for capture commands
    uint16_t m_mcast_port;

    // local tcp port listening for incoming tiles
    uint16_t m_tile_recv_port;

    // precomputed hemisphere sensor grid from imaging.h
    Sensor m_sensor;

    // hold-back queue enforcing total order on capture commands
    HoldBackQueue m_hbq;

    // tile aggregator
    Aggregator m_agg;

    // udp socket joined to the capture multicast group
    Socket m_mcast_sock;

    // flag controlling worker background loop
    std::atomic<bool> m_running{false};

    // background thread for multicast reception
    std::thread m_mcast_thr;
};

}  // namespace ss
