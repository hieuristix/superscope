
#include "protocols/failure.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

using namespace ss;
using namespace std::chrono_literals;

int main() {
    std::atomic<int> failures{0};
    std::atomic<NodeId> failed_id{0};

    NodeInfo node1{};
    node1.id = 1;
    node1.hb = {"127.0.0.1", 19101};

    NodeInfo node2{};
    node2.id = 2;
    node2.hb = {"127.0.0.1", 19102};

    FailureDetector detector1(
        node1.id, node1.hb,
        [&](NodeId dead) {
            failed_id = dead;
            ++failures;
        });

    FailureDetector detector2(
        node2.id, node2.hb,
        [](NodeId) {});

    detector1.update_peers({node1, node2});
    detector2.update_peers({node1, node2});

    detector1.start();
    detector2.start();

    // Verify that healthy peers remain alive.
    std::this_thread::sleep_for(3s);

    if (!detector1.is_alive(2) ||
        !detector2.is_alive(1) ||
        failures.load() != 0) {
        std::cerr << "FAIL: Healthy peer detection\n";
        return 1;
    }

    std::cout << "PASS: Healthy peers remain alive\n";

    // Simulate heartbeat loss from node 2.
    detector2.stop();

    auto deadline = std::chrono::steady_clock::now() + 4s;

    while (failures.load() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(50ms);
    }

    if (detector1.is_alive(2) ||
        failures.load() != 1 ||
        failed_id.load() != 2) {
        std::cerr << "FAIL: Crash detection\n";
        return 1;
    }

    std::cout << "PASS: Failed peer detected\n";

    // Ensure the failure callback is not repeated.
    std::this_thread::sleep_for(2s);

    if (failures.load() != 1) {
        std::cerr << "FAIL: Duplicate failure callback\n";
        return 1;
    }

    std::cout << "PASS: No duplicate failure callback\n";

    detector1.stop();

    std::cout << "All failure detector tests passed\n";
    return 0;
}
