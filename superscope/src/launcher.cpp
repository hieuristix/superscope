#include "launcher.h"
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <limits>
#include <utility>

namespace ss {

#ifdef __linux__
static constexpr const char* kContainerCli = "podman";
#else
static constexpr const char* kContainerCli = "container";
#endif

static int run_cmd(const std::vector<std::string>& args) {
    pid_t pid = fork();
    if (pid == 0) {
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& s : args)
            argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        std::perror("execvp");
        std::_Exit(1);
    }
    int status = 0;
    if (pid > 0) waitpid(pid, &status, 0);
    return status;
}

Launcher::Launcher(std::string root, uint32_t offset)
    : m_root(std::move(root))
    , m_offset(offset)
    , m_next_id(offset + 1)
    , m_rng(std::random_device{}()) {}

Launcher::~Launcher() {
    cleanup();
}

bool Launcher::spawn_container(const std::string& name,
                               uint32_t           id,
                               double             alt,
                               double             inc,
                               double             anom) const {
    std::vector<std::string> cmd = {kContainerCli, "run", "-d", "--name", name};
#ifdef __linux__
    cmd.insert(cmd.end(), {"--network", "podman"});
    cmd.insert(cmd.end(), {"-v", m_root + ":/src:z"});
#else
    cmd.insert(cmd.end(), {"-v", m_root + ":/src"});
#endif
    cmd.insert(cmd.end(), {
                              "superscope-dev",
                              "/src/build-linux/superscope/server",
                              "--id",
                              std::to_string(id),
                              "--alt",
                              std::to_string(alt),
                              "--inc",
                              std::to_string(inc),
                              "--anom",
                              std::to_string(anom),
                          });
    return run_cmd(cmd) == 0;
}

bool Launcher::kill_containers(const std::vector<std::string>& names) const {
    if (names.empty()) return true;
#ifdef __linux__
    std::vector<std::string> cmd = {kContainerCli, "rm", "-f"};
#else
    std::vector<std::string> cmd = {kContainerCli, "delete", "--force"};
#endif
    cmd.insert(cmd.end(), names.begin(), names.end());
    return run_cmd(cmd) == 0;
}

std::vector<uint32_t> Launcher::up(uint32_t count) {
    std::vector<uint32_t> spawned;
    if (count == 0) return spawned;

    std::uniform_real_distribution<double> alt_dist(300.0, 1200.0);
    std::uniform_real_distribution<double> inc_dist(0.0, 180.0);
    std::uniform_real_distribution<double> anom_dist(0.0, 360.0);

    spawned.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (m_next_id == 0) {
            std::cerr << "Node ID space exhausted.\n";
            break;
        }
        uint32_t    id   = m_next_id++;
        std::string name = "sat-" + std::to_string(id);
        if (spawn_container(name, id, alt_dist(m_rng), inc_dist(m_rng), anom_dist(m_rng))) {
            m_containers.emplace(id, std::move(name));
            spawned.push_back(id);
        } else {
            std::cerr << "Failed to start " << name << "\n";
        }
    }
    return spawned;
}

bool Launcher::down(uint32_t id) {
    auto it = m_containers.find(id);
    if (it == m_containers.end()) return false;
    if (!kill_containers({it->second})) return false;
    m_containers.erase(it);
    return true;
}

uint32_t Launcher::down_leader() {
    if (m_containers.empty()) return 0;
    auto     it = std::prev(m_containers.end());
    uint32_t id = it->first;
    if (!kill_containers({it->second})) return 0;
    m_containers.erase(it);
    return id;
}

std::vector<uint32_t> Launcher::down_random(uint32_t count) {
    if (count == 0 || count > m_containers.size()) return {};

    std::vector<uint32_t> ids = active_ids();
    std::shuffle(ids.begin(), ids.end(), m_rng);
    ids.resize(count);

    std::vector<std::string> names;
    names.reserve(count);
    for (uint32_t id : ids)
        names.push_back(m_containers.at(id));

    if (!kill_containers(names)) return {};
    for (uint32_t id : ids)
        m_containers.erase(id);
    return ids;
}

void Launcher::cleanup() {
    if (m_containers.empty()) return;
    std::vector<std::string> names;
    names.reserve(m_containers.size());
    for (const auto& [_, name] : m_containers)
        names.push_back(name);
    kill_containers(names);
    m_containers.clear();
}

bool Launcher::has(uint32_t id) const {
    return m_containers.find(id) != m_containers.end();
}

std::vector<uint32_t> Launcher::active_ids() const {
    std::vector<uint32_t> ids;
    ids.reserve(m_containers.size());
    for (const auto& [id, _] : m_containers)
        ids.push_back(id);
    return ids;
}

}  // namespace ss
