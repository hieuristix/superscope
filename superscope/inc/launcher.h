#pragma once
#include <sys/types.h>
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace ss {

// manages spawning, tracking, and killing satellites
struct Launcher {
    // initialize launcher with project root, optional starting node id offset, lan mode, and bind ip
    Launcher(std::string root, uint32_t offset = 0, bool lan = false, std::string bind_ip = {});

    // stop and remove any remaining satellites
    ~Launcher();

    // spawn `count` new satellites; return the list of spawned ids
    std::vector<uint32_t> up(uint32_t count);

    // kill a specific running satellite by id; return true on success
    bool down(uint32_t id);

    // kill the highest-id running satellite; return its id (0 if none)
    uint32_t down_leader();

    // kill `count` randomly chosen running satellites; return the killed ids
    std::vector<uint32_t> down_random(uint32_t count);

    // kill and remove all satellites managed by this launcher
    void cleanup();

    // return true if a satellite with `id` is currently tracked
    bool has(uint32_t id) const;

    // return the number of currently tracked satellites
    size_t count() const { return m_containers.size(); }

    // return the configured id offset
    uint32_t offset() const { return m_offset; }

    // return true when running native host processes for multi-machine lan mode
    bool lan() const { return m_lan; }

    // return the configured bind ip (empty if auto-detected)
    const std::string& bind_ip() const { return m_bind_ip; }

    // return sorted ids of all currently tracked satellites
    std::vector<uint32_t> active_ids() const;

 private:
    // spawn a single satellite container with the given orbital parameters
    bool spawn_container(const std::string& name,
                         uint32_t           id,
                         double             alt,
                         double             inc,
                         double             anom) const;

    // spawn a single native satellite process for lan mode; writes child pid on success
    bool spawn_native(const std::string& name,
                      uint32_t           id,
                      double             alt,
                      double             inc,
                      double             anom,
                      pid_t&             out_pid) const;

    // remove one or more containers by name via the container runtime
    bool kill_containers(const std::vector<std::string>& names) const;

    // kill one or more native satellite processes
    bool kill_native(const std::vector<uint32_t>& ids);

    // repository root containing build-net/superscope/server for lan mode
    std::string m_root;

    // manual id offset so multiple launchers do not collide
    uint32_t m_offset;

    // when true, launch native server binaries on the host network instead of containers
    bool m_lan;

    // optional ipv4 address passed via --ip (and SS_BIND_IP) in lan mode
    std::string m_bind_ip;

    // next node id to assign on `up`
    uint32_t m_next_id;

    // active satellites keyed by node id (sorted ascending; rbegin is leader)
    std::map<uint32_t, std::string> m_containers;

    // child pids for active native satellites in lan mode
    std::map<uint32_t, pid_t> m_pids;

    // random generator for orbital params and `down random`
    std::mt19937 m_rng;
};

}  // namespace ss
