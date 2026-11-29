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

// binary heap tree rooted at m_root_id (index 0), remaining nodes sorted by id
struct BinaryTreeTopology {
    // create a binary tree view centered on local_id
    explicit BinaryTreeTopology(NodeId local_id);

    // set which node id is the root (leader) at index 0
    void set_root(NodeId root_id);

    // insert a member and rebuild the tree order
    void add_member(const NodeInfo& info);

    // remove a member and rebuild the tree order
    void remove_member(NodeId id);

    // replace all members and rebuild the tree order
    void set_members(const std::vector<NodeInfo>& members);

    // return parent node info, or nullopt if this node is the root
    std::optional<NodeInfo> parent() const;

    // return 0, 1, or 2 child nodes of this node
    std::vector<NodeInfo> children() const;

    // return all member ids in heap order
    std::vector<NodeId> all_ids() const;

    // return all member node info in heap order
    std::vector<NodeInfo> all_members() const;

private:
    // rebuild m_order with m_root_id at index 0 and remaining ids sorted
    void rebuild();

    // find the index of m_local_id in m_order (-1 if absent)
    int local_index() const;

    // id of the local satellite
    NodeId m_local_id;

    // id of the tree root (leader)
    NodeId m_root_id{0};

    // heap-ordered active member ids (index 0 is root)
    std::vector<NodeId> m_order;

    // lookup table from node id to full endpoints
    std::unordered_map<NodeId, NodeInfo> m_info;

    // guards concurrent access across server threads
    mutable std::mutex m_mtx;
};

} // namespace ss
