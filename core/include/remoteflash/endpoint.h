#pragma once

#include <cstdint>
#include <optional>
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

}  // namespace remoteflash
