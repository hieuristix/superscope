#pragma once
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>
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

    // tile width in pixels
    uint32_t w{0};

    // tile height in pixels
    uint32_t h{0};

    // row-major normalized pixel intensities in [0, 1]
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

    // initialize aggregator with local id and transport/result callbacks
    Aggregator(NodeId local_id, SendTileFn send_fn, OnResultReady on_ready);

    // submit a tile captured by this node's local sensor
    void submit_local(const Tile& tile);

    // submit a tile received over the network from another satellite
    void on_remote_tile(NodeId from, const Tile& tile);

    // update routing info when swarm membership or leader changes
    void update_topology(const std::vector<NodeInfo>& members, NodeId leader_id);

 private:
    // the collection of tiles received from children plus local tile
    struct Epoch {
        std::optional<Tile>              local;
        std::unordered_map<NodeId, Tile> received;
    };

    // reduce and forward resulting tile to parent
    void try_flush(SeqNum seq);

    // merge tiles together using weighted average
    static Tile reduce_tiles(const Tile& a, const Tile& b);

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
    std::unordered_map<SeqNum, EpochState> m_epochs;

    // m_epochs' lock
    std::mutex m_mtx;
};

}  // namespace ss
