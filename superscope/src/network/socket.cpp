#include "network/socket.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace ss {

Socket::Socket(int fd) : m_fd(fd) {}
Socket::~Socket() {
    close();
}
Socket::Socket(Socket&& o) noexcept : m_fd(o.m_fd) {
    o.m_fd = -1;
}
Socket& Socket::operator=(Socket&& o) noexcept {
    if (this != &o) {
        close();
        m_fd   = o.m_fd;
        o.m_fd = -1;
    }
    return *this;
}
void Socket::close() {
    if (m_fd >= 0) {
        ::shutdown(m_fd, SHUT_RDWR);
        ::close(m_fd);
        m_fd = -1;
    }
}

uint16_t Socket::local_port() const {
    if (m_fd < 0) return 0;
    sockaddr_in a{};
    socklen_t   len = sizeof(a);
    if (getsockname(m_fd, (sockaddr*)&a, &len) < 0) return 0;
    return ntohs(a.sin_port);
}

static void set_opt(int fd, int lvl, int opt, int val = 1) {
    setsockopt(fd, lvl, opt, &val, sizeof(val));
}

Socket Socket::tcp_server(uint16_t port, int backlog) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    Socket s(fd);
    set_opt(fd, SOL_SOCKET, SO_REUSEADDR);
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = INADDR_ANY;
    a.sin_port        = htons(port);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) < 0)
        throw std::runtime_error("bind failed port " + std::to_string(port));
    if (listen(fd, backlog) < 0) throw std::runtime_error("listen failed");
    return s;
}

void Socket::set_timeouts(int fd, int recv_ms, int send_ms) {
    if (fd < 0) return;
    if (recv_ms > 0) {
        timeval tv{recv_ms / 1000, (recv_ms % 1000) * 1000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    if (send_ms > 0) {
        timeval tv{send_ms / 1000, (send_ms % 1000) * 1000};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
}

Socket Socket::tcp_client(const std::string& ip, uint16_t port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    Socket      s(fd);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port   = htons(port);
    inet_pton(AF_INET, ip.c_str(), &a.sin_addr);

    int flags = fcntl(fd, F_GETFL, 0);
    if (timeout_ms > 0 && flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = connect(fd, (sockaddr*)&a, sizeof(a));
    if (rc < 0) {
        int err = errno;
        if (err == EINPROGRESS && timeout_ms > 0) {
            pollfd pfd{.fd = fd, .events = POLLOUT, .revents = 0};
            int    pr = poll(&pfd, 1, timeout_ms);
            if (pr == 0) {
                err = ETIMEDOUT;
            } else if (pr < 0) {
                err = errno;
            } else {
                socklen_t len = sizeof(err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) err = errno;
            }
        }
        if (err != 0) {
            throw std::runtime_error("connect failed to " + ip + ":" + std::to_string(port) +
                                     ": " + std::strerror(err));
        }
    }

    if (timeout_ms > 0 && flags >= 0) fcntl(fd, F_SETFL, flags);
    if (timeout_ms > 0) set_timeouts(fd, 0, 2000);
    return s;
}

Socket Socket::udp_sender() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    return Socket(fd);
}

Socket Socket::udp_broadcast() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    set_opt(fd, SOL_SOCKET, SO_BROADCAST);
    return Socket(fd);
}

Socket Socket::udp_listener(uint16_t port, bool broadcast) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    Socket s(fd);
    // port 0 must get a unique port; reuse options let the kernel hand out one in use
    if (port != 0) {
        set_opt(fd, SOL_SOCKET, SO_REUSEADDR);
#ifdef SO_REUSEPORT
        set_opt(fd, SOL_SOCKET, SO_REUSEPORT);
#endif
    }
    if (broadcast) set_opt(fd, SOL_SOCKET, SO_BROADCAST);
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = INADDR_ANY;
    a.sin_port        = htons(port);
    if (bind(fd, (sockaddr*)&a, sizeof(a)) < 0)
        throw std::runtime_error("bind failed port " + std::to_string(port));
    return s;
}

std::string detect_local_ipv4() {
    if (const char* env_ip = std::getenv("SS_BIND_IP"); env_ip && *env_ip) return env_ip;
    ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) != 0) return "127.0.0.1";
    std::string result = "127.0.0.1";
    for (ifaddrs* cur = ifa; cur; cur = cur->ifa_next) {
        if (!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET) continue;
        if (!(cur->ifa_flags & IFF_UP) || (cur->ifa_flags & IFF_LOOPBACK)) continue;
        char  buf[INET_ADDRSTRLEN]{};
        auto* sin = reinterpret_cast<sockaddr_in*>(cur->ifa_addr);
        if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
            result = buf;
            break;
        }
    }
    freeifaddrs(ifa);
    return result;
}

Socket Socket::mcast_sender(const std::string&, uint8_t ttl) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    set_opt(fd, IPPROTO_IP, IP_MULTICAST_LOOP);
    in_addr iface{};
    inet_pton(AF_INET, detect_local_ipv4().c_str(), &iface);
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface));
    return Socket(fd);
}

Socket Socket::mcast_recv(const std::string& group, uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error("socket failed");
    Socket s(fd);
    set_opt(fd, SOL_SOCKET, SO_REUSEADDR);
#ifdef SO_REUSEPORT
    set_opt(fd, SOL_SOCKET, SO_REUSEPORT);
#endif
    sockaddr_in a = {
        .sin_family = AF_INET,
        .sin_port   = htons(port),
        .sin_addr   = {.s_addr = INADDR_ANY},
    };
    if (bind(fd, (sockaddr*)&a, sizeof(a)) < 0)
        throw std::runtime_error("bind failed port " + std::to_string(port));
    ip_mreq m{};
    inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr);
    inet_pton(AF_INET, detect_local_ipv4().c_str(), &m.imr_interface);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) < 0) {
        m.imr_interface.s_addr = INADDR_ANY;
        if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) < 0)
            throw std::runtime_error("IP_ADD_MEMBERSHIP failed");
    }
    return s;
}

Socket Socket::mcast_duplex(const std::string& group,
                            uint16_t           port,
                            bool               broadcast,
                            uint8_t            ttl) {
    Socket s = (port == 0) ? Socket::udp_listener(0, broadcast)
                           : Socket::mcast_recv(group, port);
    if (broadcast) set_opt(s.fd(), SOL_SOCKET, SO_BROADCAST);
    set_opt(s.fd(), IPPROTO_IP, IP_MULTICAST_LOOP);
    setsockopt(s.fd(), IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    in_addr iface{};
    inet_pton(AF_INET, detect_local_ipv4().c_str(), &iface);
    setsockopt(s.fd(), IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface));
    return s;
}

void Socket::send_to(const void* data, size_t len, const std::string& ip, uint16_t port) const {
    if (m_fd < 0) return;
    sockaddr_in d{};
    d.sin_family = AF_INET;
    d.sin_port   = htons(port);
    inet_pton(AF_INET, ip.c_str(), &d.sin_addr);
    sendto(m_fd, data, len, 0, reinterpret_cast<sockaddr*>(&d), sizeof(d));
}

}  // namespace ss
