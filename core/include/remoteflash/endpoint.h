#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

namespace remoteflash {

// IPv4 endpoint. `ip` is in network byte order, `port` in host byte order.
struct Endpoint {
    uint32_t ip = 0;
    uint16_t port = 0;

    bool operator==(const Endpoint&) const = default;
    std::string ipString() const;
    std::string toString() const;
    static std::optional<Endpoint> resolve(const std::string& host, uint16_t port);
    // Returns the local IPv4 address the OS would route out of to reach `peer`
    // (or a default outbound route when `peer.ip == 0`). No packets are sent.
    static std::string localIpFor(const Endpoint& peer);
};

// The wire form used by relay_protocol.h for forwarder/peer endpoints: 4
// address bytes then 2 port bytes, both network order.
inline Endpoint endpointFromWire(const uint8_t ipNbo[4], const uint8_t portNbo[2]) {
    Endpoint ep;
    std::memcpy(&ep.ip, ipNbo, 4);
    ep.port = static_cast<uint16_t>((portNbo[0] << 8) | portNbo[1]);
    return ep;
}

}  // namespace remoteflash
