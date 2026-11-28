#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace remoteflash {

// IPv4 endpoint. `ip` is in network byte order, `port` in host byte order.
struct Endpoint {
    uint32_t ip = 0;
    uint16_t port = 0;

    bool operator==(const Endpoint&) const = default;
    std::string toString() const;
    static std::optional<Endpoint> resolve(const std::string& host, uint16_t port);
};

// Blocking UDP socket for dedicated I/O threads. sendTo and recvFrom may be
// called concurrently from different threads.
class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // bindPort 0 picks an ephemeral port.
    bool open(uint16_t bindPort, int bufferBytes = 4 * 1024 * 1024);
    void close();

    bool sendTo(const Endpoint& to, std::span<const uint8_t> data);
    // Returns the datagram size, or -1 on timeout or error.
    int recvFrom(Endpoint& from, std::span<uint8_t> buf, int timeoutMs);

private:
    intptr_t fd_ = -1;
};

}  // namespace remoteflash
