#include "server/worker.h"
#include <cmath>
#include <filesystem>

namespace ss {

namespace {

// load the sky map once per process on first capture (prefer linear HDR EXR)
const Image& shared_skybox() {
    static Image skybox = []() {
        Image img;
        const std::filesystem::path assets = std::filesystem::path{SS_ROOT_DIR} / "assets";
        const std::filesystem::path exr    = assets / "starmap_2020_8k.exr";
        const std::filesystem::path jpg    = assets / "sky_tonemap_texture.jpg";
        load_image(std::filesystem::exists(exr) ? exr : jpg, img);
        return img;
    }();
    return skybox;
}

}  // namespace

WorkerCtx::WorkerCtx(NodeId id, const CameraFOV& fov, const OrbitalCoords& orbit,
                     const std::string& mg, uint16_t mp, uint16_t trp,
                     Aggregator::OnResultReady on_result)
    : m_id(id),
      m_orbit(orbit),
      m_mcast_group(mg),
      m_mcast_port(mp),
      m_tile_recv_port(trp),
      m_sensor{.width = fov.w, .height = fov.h, .fov_y_deg = static_cast<float>(fov.v_deg)},
      m_hbq(id, [this](SeqNum s, const std::vector<uint8_t>& p) { on_capture(s, p); }),
      m_agg(id, std::move(on_result)) {
    init_sensor(m_sensor);
}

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
    float u = static_cast<float>(std::fmod(m_orbit.anomaly_deg, 360.0) / 360.0);
    float v = static_cast<float>(std::fmod(m_orbit.inclination_deg, 180.0) / 180.0);
    if (u < 0.0f) u += 1.0f;
    if (v < 0.0f) v += 1.0f;

    Image           out_img;
    constexpr float kExposureTime = 0.1f;
    expose(glm::vec2{u, v}, m_sensor, shared_skybox(), out_img, kExposureTime);

    Tile local = {
        .id     = static_cast<uint32_t>(m_id),
        .seq    = seq,
        .hops   = 1,
        .w      = out_img.width,
        .h      = out_img.height,
        .pixels = std::move(out_img.buffer),
    };
    m_agg.submit_local(local);
}

}  // namespace ss
