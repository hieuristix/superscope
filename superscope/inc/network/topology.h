#pragma once
#include "network/types.h"
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace ss {

// unidirectional logical ring ordered by ascending node id
struct RingTopology {
    // create a ring view centered on local_id
    explicit RingTopology(NodeId local_id);

    // insert a member and keep the ring sorted by id
    void add_member(const NodeInfo& info);

    // remove a member from the ring
    void remove_member(NodeId id);

    // replace all members and sort the ring
    void set_members(const std::vector<NodeInfo>& members);

    // return the clockwise successor tcp endpoint
    std::optional<Endpoint> next_hop() const;

    // return predecessor and successor node info
    std::vector<NodeInfo> peers() const;

    // return sorted list of all member ids
    std::vector<NodeId> all_ids() const;

    // return sorted list of all member node info
    std::vector<NodeInfo> all_members() const;

private:
    // find the index of this node in m_order (-1 if absent)
    int local_index() const;

    // id of the local satellite
    NodeId m_local_id;

    // sorted ring order of active member ids
    std::vector<NodeId> m_order;

    // lookup table from node id to full endpoints
    std::unordered_map<NodeId, NodeInfo> m_info;

    // guards concurrent access across server threads
    mutable std::mutex m_mtx;
};

// complete binary tree stored in a flat array (index 0 is the leader)
struct BinaryTreeTopology {
    // create a binary tree view centered on local_id
    explicit BinaryTreeTopology(NodeId local_id);

    // build tree with root_id at index 0 and all other members after it
    void build(NodeId root_id, const std::vector<NodeInfo>& members);

    // adopt a pre-built tree broadcast from the leader as-is
    void set_tree(const std::vector<NodeInfo>& ordered);

    // return parent node info, or nullopt if this node is the root
    std::optional<NodeInfo> parent() const;

    // return 0, 1, or 2 child nodes of this node
    std::vector<NodeInfo> children() const;

    // number of tree levels below this node (0 for leaves)
    int levels_below() const;

    // compute sub-rectangle assigned to this node by halving down to min_tile
    TileRect tile_rect(uint32_t full_w, uint32_t full_h, uint32_t min_tile = kMinTileSize) const;

    // return all members in level-order (index 0 is root)
    std::vector<NodeInfo> all_members() const;

private:
    // find the index of this node in m_nodes (-1 if absent)
    int local_index() const;

    // id of the local satellite
    NodeId m_local_id{0};

    // level-order binary tree array (index 0 is root)
    std::vector<NodeInfo> m_nodes;

    // guards concurrent access across server threads
    mutable std::mutex m_mtx;
};

} // namespace ss
