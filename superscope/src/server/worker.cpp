#include "server/worker.h"

namespace ss {

WorkerCtx::WorkerCtx(NodeId id, const CameraFOV& fov, const OrbitalCoords& orbit,
                     const std::string& mg, uint16_t mp, uint16_t trp,
                     Aggregator::OnResultReady on_result)
    : m_id(id),
      m_orbit(orbit),
      m_mcast_group(mg),
      m_mcast_port(mp),
      m_tile_recv_port(trp),
      m_sensor(fov),
      m_hbq(id, [this](SeqNum s, const std::vector<uint8_t>& p) { on_capture(s, p); }),
      m_agg(id, std::move(on_result)) {}

WorkerCtx::~WorkerCtx() { stop(); }

void WorkerCtx::start() {
    m_hbq.start(m_mcast_group, m_mcast_port);
    m_agg.start(m_tile_recv_port);
}

void WorkerCtx::stop() {
    m_hbq.stop();
    m_agg.stop();
}

void WorkerCtx::update_topology(const std::vector<NodeInfo>& members, NodeId leader_id) {
    m_hbq.on_leader_changed(leader_id);
    m_agg.update_topology(members, leader_id);
}

void WorkerCtx::on_capture(SeqNum seq, const std::vector<uint8_t>&) {
    Tile local = m_sensor.capture(m_id, seq, m_orbit);
    m_agg.submit_local(local);
}

}  // namespace ss
