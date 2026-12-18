#include "server/worker.h"
#include <algorithm>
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
    TileRect           rect           = m_agg.local_rect(m_sensor.width, m_sensor.height);
    constexpr uint32_t kBaseRaysPerPx = 1;
    constexpr uint32_t kMaxRaysPerPx  = 256;
    uint64_t           full_px        = static_cast<uint64_t>(m_sensor.width) * m_sensor.height;
    uint64_t           tile_px        = std::max<uint64_t>(1, static_cast<uint64_t>(rect.w) * rect.h);
    uint32_t           num_rays       = static_cast<uint32_t>(
        std::clamp<uint64_t>(kBaseRaysPerPx * (full_px / tile_px), kBaseRaysPerPx, kMaxRaysPerPx));

    Image           out_img;
    constexpr float kExposureTime = 0.1f;
    // Shared target (Galactic Center) so parent/child sub-rects blend seamlessly
    expose_rect(glm::vec2{0.76f, 0.65f}, m_sensor, shared_skybox(), rect.x, rect.y, rect.w, rect.h,
                out_img, kExposureTime, num_rays);

    // Pack as pre-multiplied (r*w, g*w, b*w, w) so merging is plain addition
    size_t             npix = static_cast<size_t>(out_img.width) * out_img.height;
    std::vector<float> weighted(npix * 4);
    float              w = static_cast<float>(num_rays);
    for (size_t i = 0; i < npix; ++i) {
        weighted[i * 4 + 0] = out_img.buffer[i * 3 + 0] * w;
        weighted[i * 4 + 1] = out_img.buffer[i * 3 + 1] * w;
        weighted[i * 4 + 2] = out_img.buffer[i * 3 + 2] * w;
        weighted[i * 4 + 3] = w;
    }
    Tile local = {
        .id     = static_cast<uint32_t>(m_id),
        .seq    = seq,
        .hops   = num_rays,
        .x      = rect.x,
        .y      = rect.y,
        .w      = out_img.width,
        .h      = out_img.height,
        .pixels = std::move(weighted),
    };
    m_agg.submit_local(local);
}

}  // namespace ss
