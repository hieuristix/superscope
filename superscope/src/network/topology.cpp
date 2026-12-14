#include "network/topology.h"
#include <algorithm>

namespace ss {

RingTopology::RingTopology(NodeId local_id) : m_local_id(local_id) {}

void RingTopology::add_member(const NodeInfo& info) {
    std::lock_guard<std::mutex> lk(m_mtx);
    if (m_info.count(info.id)) return;
    m_info[info.id] = info;
    m_order.push_back(info.id);
    std::sort(m_order.begin(), m_order.end());
}

void RingTopology::remove_member(NodeId id) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_info.erase(id);
    m_order.erase(std::remove(m_order.begin(), m_order.end(), id), m_order.end());
}

void RingTopology::set_members(const std::vector<NodeInfo>& members) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_order.clear();
    m_info.clear();
    for (const auto& m : members) {
        if (m_info.count(m.id)) continue;
        m_info[m.id] = m;
        m_order.push_back(m.id);
    }
    std::sort(m_order.begin(), m_order.end());
}

int RingTopology::local_index() const {
    for (int i = 0; i < (int)m_order.size(); ++i)
        if (m_order[i] == m_local_id) return i;
    return -1;
}

std::optional<Endpoint> RingTopology::next_hop() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    if (m_order.size() < 2) return std::nullopt;
    int i = local_index();
    if (i < 0) return std::nullopt;
    return m_info.at(m_order[(i + 1) % m_order.size()]).tcp;
}

std::vector<NodeInfo> RingTopology::peers() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    std::vector<NodeInfo> out;
    int n = (int)m_order.size();
    if (n < 2) return out;
    int i = local_index();
    if (i < 0) return out;
    out.push_back(m_info.at(m_order[(i - 1 + n) % n]));
    out.push_back(m_info.at(m_order[(i + 1) % n]));
    return out;
}

std::vector<NodeId> RingTopology::all_ids() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_order;
}

std::vector<NodeInfo> RingTopology::all_members() const {
    std::lock_guard<std::mutex> lk(m_mtx);

    std::vector<NodeInfo> out;
    out.reserve(m_order.size());
    for (NodeId id : m_order)
        out.push_back(m_info.at(id));
    return out;
}

BinaryTreeTopology::BinaryTreeTopology(NodeId local_id) : m_local_id(local_id) {}

void BinaryTreeTopology::build(NodeId root_id, const std::vector<NodeInfo>& members) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_nodes.clear();
    m_nodes.reserve(members.size());
    for (const auto& m : members)
        if (m.id == root_id) m_nodes.push_back(m);
    for (const auto& m : members)
        if (m.id != root_id) m_nodes.push_back(m);
}

void BinaryTreeTopology::set_tree(const std::vector<NodeInfo>& ordered) {
    std::lock_guard<std::mutex> lk(m_mtx);
    m_nodes = ordered;
}

std::optional<NodeInfo> BinaryTreeTopology::parent() const {
    std::lock_guard<std::mutex> lk(m_mtx);

    int i = local_index();
    if (i <= 0) return std::nullopt;
    return m_nodes[(i - 1) / 2];
}

std::vector<NodeInfo> BinaryTreeTopology::children() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    std::vector<NodeInfo> out;
    int i = local_index();
    if (i < 0) return out;
    int n = (int)m_nodes.size();
    if (2 * i + 1 < n) out.push_back(m_nodes[2 * i + 1]);
    if (2 * i + 2 < n) out.push_back(m_nodes[2 * i + 2]);
    return out;
}

int BinaryTreeTopology::levels_below() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    int                         i = local_index(), n = (int)m_nodes.size();
    if (i < 0 || n <= 1) return 0;
    int h = 0, d = 0;
    for (int k = n - 1; k > 0; k = (k - 1) / 2) ++h;
    for (int k = i; k > 0; k = (k - 1) / 2) ++d;
    return std::max(0, h - d);
}

TileRect BinaryTreeTopology::tile_rect(uint32_t full_w,
                                       uint32_t full_h,
                                       uint32_t min_tile) const {
    std::lock_guard<std::mutex> lk(m_mtx);
    TileRect                    r{0, 0, full_w, full_h};
    int                         idx = local_index(), n = (int)m_nodes.size();
    if (idx <= 0 || n <= 1) return r;

    std::vector<int> path;
    for (int cur = idx; cur > 0; cur = (cur - 1) / 2) path.push_back(cur);

    int cur = 0;
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        int  child = *it;
        bool split = (2 * cur + 2 < n) && (r.w > min_tile || r.h > min_tile);
        if (split) {
            bool right = (child == 2 * cur + 2);
            if (r.w >= r.h) {
                uint32_t half = r.w / 2;
                if (right) {
                    r.x += half;
                    r.w -= half;
                } else {
                    r.w = half;
                }
            } else {
                uint32_t half = r.h / 2;
                if (right) {
                    r.y += half;
                    r.h -= half;
                } else {
                    r.h = half;
                }
            }
        }
        cur = child;
    }
    return r;
}

std::vector<NodeInfo> BinaryTreeTopology::all_members() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_nodes;
}

int BinaryTreeTopology::local_index() const {
    for (int i = 0; i < (int)m_nodes.size(); ++i)
        if (m_nodes[i].id == m_local_id) return i;
    return -1;
}

}  // namespace ss
