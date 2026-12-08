#include "network/types.h"

namespace ss {

uint16_t port_for_node(uint16_t base, NodeId id) {
    return static_cast<uint16_t>(base + (id % 1000));
}

} // namespace ss
