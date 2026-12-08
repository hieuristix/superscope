#include "network/types.h"

namespace ss {

inline uint16_t port_for_node(const std::string& ip, uint16_t base, NodeId id) {
    return (ip == "127.0.0.1") ? static_cast<uint16_t>(base + id) : base;
}

} // namespace ss
