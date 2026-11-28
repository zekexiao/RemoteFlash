#pragma once

#include <cstdint>
#include <span>

#include "remoteflash/endpoint.h"

namespace remoteflash {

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
