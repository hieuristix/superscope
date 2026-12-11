#pragma once
#include <string>
#include <vector>
#include "imaging.h"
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

    // start multicast reception and aggregator tile listener
    void start();

    // return the port the tile listener actually bound (0 before start)
    uint16_t tile_port() const { return m_agg.bound_port(); }

    // stop multicast reception and aggregator tile listener
    void stop();

    // forward updated swarm membership and leader id to the aggregator and hold-back queue
    void update_topology(const std::vector<NodeInfo>& members, NodeId leader_id);

 private:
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
};

}  // namespace ss
