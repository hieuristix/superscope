#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>
#include "network/socket.h"
#include "network/topology.h"
#include "network/types.h"

namespace ss {

// grayscale sub-image tile produced by sensors and combined by aggregation
struct Tile {
    // id of the originating satellite
    uint32_t id{0};

    // capture epoch sequence number this tile belongs to
    uint64_t seq{0};

    // number of satellites already merged into this tile
    // this is needed to compute the weight during merging
    uint32_t hops{0};

    // sub-rect origin in full capture image
    uint32_t x{0}, y{0};

    // tile width in pixels
    uint32_t w{0};

    // tile height in pixels
    uint32_t h{0};

    // row-major pre-multiplied (r*w, g*w, b*w, w) floats where w = accumulated rays
    std::vector<float> pixels;
};

// serialize a tile into a wire-format byte buffer
std::vector<uint8_t> encode_tile(const Tile& t);

// deserialize a tile from a wire-format byte buffer
bool decode_tile(const uint8_t* data, size_t len, Tile& out);

// tile aggregation across the swarm
// this perform reduction on its children where the pixel values
struct Aggregator {
    // send a tile to another node's tcp endpoint
    using SendTileFn = std::function<void(const Endpoint&, const Tile&)>;

    // invoked when a final aggregated result is ready locally
    using OnResultReady = std::function<void(const Tile&)>;

    // initialize aggregator with built-in tcp transport
    Aggregator(NodeId local_id, OnResultReady on_ready);

    // initialize aggregator with custom send callback (e.g. socketless unit tests)
    Aggregator(NodeId local_id, SendTileFn send_fn, OnResultReady on_ready);

    // stop tile listener thread and close socket
    ~Aggregator();

    // bind tcp tile listener on tile_port and start receive thread
    void start(uint16_t tile_port);

    // return the port the tile listener actually bound (0 before start)
    uint16_t bound_port() const { return m_srv.local_port(); }

    // stop tile receive loop and close listener socket
    void stop();

    // submit a tile captured by this node's local sensor
    void submit_local(const Tile& tile);

    // submit a tile received over the network from another satellite
    void on_remote_tile(NodeId from, const Tile& tile);

    // update routing info when swarm membership or leader changes
    void update_topology(const std::vector<NodeInfo>& members, NodeId leader_id);

    // return this node's assigned sub-rectangle in the current tree
    TileRect local_rect(uint32_t full_w, uint32_t full_h) const;

    // fold sub-rect tile b into parent tile a
    static void fold_left(Tile& a, const Tile& b);

 private:
    using Clock = std::chrono::steady_clock;

    // the collection of tiles received from children plus local tile
    struct Epoch {
        std::optional<Tile>              local;
        std::unordered_map<NodeId, Tile> received;
        std::vector<NodeId>              expected_children;
        Clock::time_point                deadline{};
        bool                             pinned{false};
    };

    // pending outgoing tile after releasing m_mtx
    struct FlushResult {
        std::optional<Endpoint> dst;
        Tile                    tile;
    };

    // reduce and pop epoch if local and all child tiles have arrived (caller holds m_mtx)
    std::optional<FlushResult> try_flush_locked(SeqNum seq, bool force = false);

    // dispatch a completed flush result outside m_mtx
    void dispatch_flush(const std::optional<FlushResult>& res);

    // accept incoming tcp tile connections and feed them into on_remote_tile
    void recv_loop();

    // send a framed tile over tcp to dst
    void send_tile(const Endpoint& dst, const Tile& tile);

    // resolve tile tcp endpoint
    static Endpoint tile_endpoint(const NodeInfo& info);

    // unique id of the local satellite
    NodeId m_local_id;

    // callback used to transmit partial or final tiles to a target peer
    SendTileFn m_send;

    // callback invoked when final aggregation completes on this node
    OnResultReady m_on_ready;

    // latest known swarm members
    BinaryTreeTopology m_topo;

    // buffer for capture epochs
    std::unordered_map<SeqNum, Epoch> m_epochs;

    // m_epochs' lock
    std::mutex m_mtx;

    // listening tcp socket for incoming tiles
    Socket m_srv;

    // flag controlling recv_loop
    std::atomic<bool> m_running{false};

    // background thread running recv_loop
    std::thread m_thr;
};

}  // namespace ss
