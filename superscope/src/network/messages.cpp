#include "network/messages.h"
#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ss {

std::vector<uint8_t> encode_header(const PacketHeader& h) {
    PacketHeader w = h;
    w.sender_id    = htonl(h.sender_id);
    w.payload_len  = htonl(h.payload_len);
    std::vector<uint8_t> out(sizeof(w));
    std::memcpy(out.data(), &w, sizeof(w));
    return out;
}

bool decode_header(const uint8_t* buf, size_t len, PacketHeader& out) {
    if (len < sizeof(PacketHeader)) return false;
    std::memcpy(&out, buf, sizeof(PacketHeader));
    if (out.magic[0] != 'S' || out.magic[1] != 'S') return false;
    out.sender_id   = ntohl(out.sender_id);
    out.payload_len = ntohl(out.payload_len);
    return true;
}

std::vector<uint8_t> build_packet(MsgType type, NodeId sender, const void* payload, size_t len) {
    PacketHeader h = {
        .magic       = {'S', 'S'},
        .type        = type,
        ._pad        = 0,
        .sender_id   = sender,
        .payload_len = (uint32_t)(len),
    };
    std::vector<uint8_t> out = encode_header(h);
    if (payload && len > 0) {
        const auto* p = static_cast<const uint8_t*>(payload);
        out.insert(out.end(), p, p + len);
    }
    return out;
}

uint64_t hton64(uint64_t v) {
    uint32_t hi  = htonl(static_cast<uint32_t>(v >> 32));
    uint32_t lo  = htonl(static_cast<uint32_t>(v & 0xFFFFFFFFu));
    uint64_t out = 0;
    std::memcpy(&out, &hi, 4);
    std::memcpy(reinterpret_cast<uint8_t*>(&out) + 4, &lo, 4);
    return out;
}

uint64_t ntoh64(uint64_t v) {
    return hton64(v);
}

}  // namespace ss
