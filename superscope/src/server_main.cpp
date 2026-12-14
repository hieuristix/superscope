#include "server.h"
#include "logger.h"
#include "network/socket.h"
#include <csignal>
#include <limits>
#include <random>
#include <thread>

int main(int argc, char* argv[]) {
    using namespace ss;
    ss_init_logger();
    std::signal(SIGPIPE, SIG_IGN);

    std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<uint32_t> id_dist(1, std::numeric_limits<uint32_t>::max());
    std::uniform_real_distribution<double> alt_dist(300.0, 1200.0);
    std::uniform_real_distribution<double> inc_dist(0.0, 180.0);
    std::uniform_real_distribution<double> anom_dist(0.0, 360.0);

    NodeId      id = id_dist(rng);
    std::string ip = detect_local_ipv4();
    OrbitalCoords orbit = {
        .altitude_km     = alt_dist(rng),
        .inclination_deg = inc_dist(rng),
        .anomaly_deg     = anom_dist(rng),
    };

    for (int i = 1; i < argc - 1; ++i) {
        std::string arg = argv[i];
        if (arg == "--id")        id = (NodeId)std::stoul(argv[++i]);
        else if (arg == "--ip") {
            ip = argv[++i];
            setenv("SS_BIND_IP", ip.c_str(), 1);
        }
        else if (arg == "--alt")  orbit.altitude_km     = std::stod(argv[++i]);
        else if (arg == "--inc")  orbit.inclination_deg = std::stod(argv[++i]);
        else if (arg == "--anom") orbit.anomaly_deg     = std::stod(argv[++i]);
    }

    Endpoint tcp = {.ip = ip, .port = 0};
    Endpoint hb  = {.ip = ip, .port = 0};
    CameraFOV fov = {.h_deg = 80, .v_deg = 45, .w = 1024, .h = 512};

    ServerNode node(id, tcp, hb, fov, orbit, kDiscoveryPort);
    node.start();

    SS_SERVER_INFO(id, "running at {}:{} (hb={}, alt={:.1f} inc={:.1f} anom={:.1f})",
                   ip, node.tcp_endpoint().port, node.hb_endpoint().port,
                   orbit.altitude_km, orbit.inclination_deg, orbit.anomaly_deg);
    while (true) std::this_thread::sleep_for(std::chrono::seconds(1));
    return 0;
}
