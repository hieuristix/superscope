#pragma once
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace ss {

// manages spawning, tracking, and killing satellite containers
struct Launcher {
    // initialize launcher with project root and optional starting node id offset
    Launcher(std::string root, uint32_t offset = 0);

    // stop and remove any remaining containers
    ~Launcher();

    // spawn `count` new satellite containers; return the list of spawned ids
    std::vector<uint32_t> up(uint32_t count);

    // kill a specific running container by id; return true on success
    bool down(uint32_t id);

    // kill the highest-id running container; return its id (0 if none)
    uint32_t down_leader();

    // kill `count` randomly chosen running containers; return the killed ids
    std::vector<uint32_t> down_random(uint32_t count);

    // kill and remove all containers managed by this launcher
    void cleanup();

    // return true if a container with `id` is currently tracked
    bool has(uint32_t id) const;

    // return the number of currently tracked containers
    size_t count() const { return m_containers.size(); }

    // return the configured id offset
    uint32_t offset() const { return m_offset; }

    // return sorted ids of all currently tracked containers
    std::vector<uint32_t> active_ids() const;

 private:
    // spawn a single satellite container with the given orbital parameters
    bool spawn_container(const std::string& name,
                         uint32_t           id,
                         double             alt,
                         double             inc,
                         double             anom) const;

    // remove one or more containers by name via the container runtime
    bool kill_containers(const std::vector<std::string>& names) const;

    // repository root mounted into containers at /src
    std::string m_root;

    // manual id offset so multiple launchers do not collide
    uint32_t m_offset;

    // next node id to assign on `up`
    uint32_t m_next_id;

    // active containers keyed by node id (sorted ascending; rbegin is leader)
    std::map<uint32_t, std::string> m_containers;

    // random generator for orbital params and `down random`
    std::mt19937 m_rng;
};

}  // namespace ss
