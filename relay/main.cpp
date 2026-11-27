// tf_relay: untrusted UDP relay / rendezvous server for TypeFast.
//
// Single-threaded event loop. Registers hosts by PIN, pairs them with clients
// on lookup, then forwards opaque datagrams in both directions. The relay never
// sees plaintext or keys: TypeFast traffic is end-to-end encrypted before it
// reaches here.
//
// Portable across Windows and Linux; uses only BSD-style sockets.

#include <tf/relay_protocol.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_len_t = int;
static void closeSocket(SOCKET s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using SOCKET = int;
using socket_len_t = socklen_t;
static constexpr SOCKET INVALID_SOCK = -1;
static void closeSocket(SOCKET s) { close(s); }
#endif

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kRegistrationTtl = std::chrono::seconds(35);
constexpr auto kPairingIdleTtl = std::chrono::seconds(90);
constexpr size_t kMaxRegistrations = 4096;

std::string endpointKey(const sockaddr_storage& ss, socket_len_t len) {
    return std::string(reinterpret_cast<const char*>(&ss), len);
}

std::string endpointText(const sockaddr_storage& ss) {
    char buf[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (ss.ss_family == AF_INET) {
        const auto* a = reinterpret_cast<const sockaddr_in*>(&ss);
        inet_ntop(AF_INET, &a->sin_addr, buf, sizeof(buf));
        port = ntohs(a->sin_port);
    } else if (ss.ss_family == AF_INET6) {
        const auto* a = reinterpret_cast<const sockaddr_in6*>(&ss);
        inet_ntop(AF_INET6, &a->sin6_addr, buf, sizeof(buf));
        port = ntohs(a->sin6_port);
    }
    return std::string(buf) + ":" + std::to_string(port);
}

struct Registration {
    sockaddr_storage endpoint{};
    socket_len_t len = 0;
    Clock::time_point lastSeen{};
};

struct Pairing {
    sockaddr_storage peer{};
    socket_len_t peerLen = 0;
    Clock::time_point lastActive{};
};

int sendTo(SOCKET sock, const uint8_t* data, size_t size, const sockaddr_storage& ep, socket_len_t len) {
    return static_cast<int>(sendto(sock, reinterpret_cast<const char*>(data), static_cast<int>(size), 0,
                                   reinterpret_cast<const sockaddr*>(&ep), len));
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = tf::relay::kDefaultPort;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
    }

#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
    const SOCKET invalid = INVALID_SOCKET;
#else
    const SOCKET invalid = INVALID_SOCK;
#endif

    SOCKET sock = socket(AF_INET6, SOCK_DGRAM, 0);
    if (sock == invalid) {
        // Fall back to IPv4-only sockets on systems without IPv6.
        sock = socket(AF_INET, SOCK_DGRAM, 0);
    }
    if (sock == invalid) {
        std::fprintf(stderr, "socket() failed\n");
        return 1;
    }

    bool v6 = true;
    sockaddr_in6 addr6{};
    addr6.sin6_family = AF_INET6;
    addr6.sin6_port = htons(port);
    addr6.sin6_addr = in6addr_any;
#ifdef _WIN32
    DWORD v6only = 0;
    setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
#else
    int v6only = 0;
    setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
#endif
    if (bind(sock, reinterpret_cast<sockaddr*>(&addr6), sizeof(addr6)) != 0) {
        closeSocket(sock);
        v6 = false;
        sock = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in addr4{};
        addr4.sin_family = AF_INET;
        addr4.sin_port = htons(port);
        addr4.sin_addr.s_addr = INADDR_ANY;
        if (bind(sock, reinterpret_cast<sockaddr*>(&addr4), sizeof(addr4)) != 0) {
            std::fprintf(stderr, "bind UDP %u failed\n", port);
            return 1;
        }
    }

    // Video bursts (keyframe fragments) are highly concentrated in time; the
    // default socket buffers drop them even on loopback.
    {
        int bufSize = 8 * 1024 * 1024;
        setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
        setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    }

    std::printf("tf_relay listening on UDP %u (%s)\n", port, v6 ? "dual-stack" : "ipv4");

    std::map<std::string, Registration> hostsByPin;      // pin (6 chars) -> host endpoint
    std::map<std::string, Pairing> pairings;             // endpoint key -> peer endpoint
    std::map<std::string, std::string> pinByHostKey;     // host endpoint key -> pin

    std::array<uint8_t, 2048> buf{};
    Clock::time_point lastSweep = Clock::now();

    for (;;) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval tv{};
        tv.tv_sec = 1;
        int ready = select(static_cast<int>(sock) + 1, &fds, nullptr, nullptr, &tv);
        const auto now = Clock::now();

        if (now - lastSweep >= std::chrono::seconds(5)) {
            lastSweep = now;
            for (auto it = hostsByPin.begin(); it != hostsByPin.end();) {
                if (now - it->second.lastSeen > kRegistrationTtl) {
                    pinByHostKey.erase(endpointKey(it->second.endpoint, it->second.len));
                    std::printf("registration expired: pin %s\n", it->first.c_str());
                    it = hostsByPin.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto it = pairings.begin(); it != pairings.end();) {
                if (now - it->second.lastActive > kPairingIdleTtl)
                    it = pairings.erase(it);
                else
                    ++it;
            }
        }

        if (ready <= 0 || !FD_ISSET(sock, &fds))
            continue;

        // Drain every pending datagram per wakeup: video bursts arrive in
        // large batches and handling one packet per select cycle cannot keep up.
        for (;;) {
            sockaddr_storage from{};
            socket_len_t fromLen = sizeof(from);
            const int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()),
                                                    0, reinterpret_cast<sockaddr*>(&from), &fromLen));
            if (n <= 0)
                break;

            const std::string fromKey = endpointKey(from, fromLen);

            if (tf::relay::isControl(buf.data(), static_cast<size_t>(n))) {
                const auto type = static_cast<tf::relay::Type>(buf[4]);
                if (type == tf::relay::Type::Register && n >= static_cast<int>(tf::relay::kRegisterSize)) {
                    std::string pin(reinterpret_cast<const char*>(buf.data()) + 5, tf::relay::kPinSize);
                    if (hostsByPin.size() < kMaxRegistrations || hostsByPin.count(pin)) {
                        auto& reg = hostsByPin[pin];
                        const bool isNew = reg.lastSeen == Clock::time_point{};
                        reg.endpoint = from;
                        reg.len = fromLen;
                        reg.lastSeen = now;
                        pinByHostKey[fromKey] = pin;
                        if (isNew)
                            std::printf("registered pin %s at %s\n", pin.c_str(), endpointText(from).c_str());
                    }
                    uint8_t ack[8];
                    sendTo(sock, ack, tf::relay::writeRegisterAck(ack), from, fromLen);
                } else if (type == tf::relay::Type::Lookup && n >= static_cast<int>(tf::relay::kLookupSize)) {
                    std::string pin(reinterpret_cast<const char*>(buf.data()) + 5, tf::relay::kPinSize);
                    uint8_t reply[8];
                    auto it = hostsByPin.find(pin);
                    if (it != hostsByPin.end() && now - it->second.lastSeen <= kRegistrationTtl) {
                        // Pair in both directions; a fresh lookup replaces any stale pairing.
                        pairings[fromKey] = Pairing{it->second.endpoint, it->second.len, now};
                        pairings[endpointKey(it->second.endpoint, it->second.len)] = Pairing{from, fromLen, now};
                        sendTo(sock, reply, tf::relay::writeLookupReply(reply, tf::relay::Status::Ok), from, fromLen);
                        std::printf("paired %s with pin %s host %s\n", endpointText(from).c_str(), pin.c_str(),
                                    endpointText(it->second.endpoint).c_str());
                    } else {
                        sendTo(sock, reply, tf::relay::writeLookupReply(reply, tf::relay::Status::NotFound), from, fromLen);
                        std::printf("lookup miss: pin %s from %s\n", pin.c_str(), endpointText(from).c_str());
                    }
                }
            } else {
                // Opaque TypeFast traffic: forward to the paired peer verbatim.
                auto it = pairings.find(fromKey);
                if (it != pairings.end()) {
                    it->second.lastActive = now;
                    sendTo(sock, buf.data(), static_cast<size_t>(n), it->second.peer, it->second.peerLen);
                }
            }

            // More datagrams already waiting?
            fd_set drainfds;
            FD_ZERO(&drainfds);
            FD_SET(sock, &drainfds);
            timeval zero{};
            if (select(static_cast<int>(sock) + 1, &drainfds, nullptr, nullptr, &zero) <= 0)
                break;
        }
    }

    return 0;
}
