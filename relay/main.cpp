// tf_relay: untrusted UDP relay / rendezvous server for TypeFast.
//
// libuv event loop. Registers hosts by PIN, pairs them with clients on lookup,
// then forwards opaque datagrams in both directions. The relay never sees
// plaintext or keys: TypeFast traffic is end-to-end encrypted before it reaches
// here.
//
// Portable across Windows and Linux; libuv abstracts the socket/event details.

#include <tf/relay_protocol.h>

#include <uv.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kRegistrationTtl = std::chrono::seconds(35);
constexpr auto kPairingIdleTtl = std::chrono::seconds(90);
constexpr size_t kMaxRegistrations = 4096;

std::string endpointKey(const sockaddr* sa) {
    if (sa->sa_family == AF_INET)
        return std::string(reinterpret_cast<const char*>(sa), sizeof(sockaddr_in));
    if (sa->sa_family == AF_INET6)
        return std::string(reinterpret_cast<const char*>(sa), sizeof(sockaddr_in6));
    return {};
}

size_t endpointLen(const sockaddr* sa) {
    return sa->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
}

std::string endpointText(const sockaddr* sa) {
    char buf[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (sa->sa_family == AF_INET) {
        const auto* a = reinterpret_cast<const sockaddr_in*>(sa);
        uv_inet_ntop(AF_INET, &a->sin_addr, buf, sizeof(buf));
        port = ntohs(a->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        const auto* a = reinterpret_cast<const sockaddr_in6*>(sa);
        uv_inet_ntop(AF_INET6, &a->sin6_addr, buf, sizeof(buf));
        port = ntohs(a->sin6_port);
    }
    return std::string(buf) + ":" + std::to_string(port);
}

struct Registration {
    sockaddr_storage endpoint{};
    Clock::time_point lastSeen{};
};

struct Pairing {
    sockaddr_storage peer{};
    Clock::time_point lastActive{};
};

struct Server {
    uv_udp_t socket{};
    uv_timer_t sweepTimer{};
    std::map<std::string, Registration> hostsById;   // device id (9 digits) -> registration
    std::map<std::string, std::string> idByPin;      // pairing pin (6 digits) -> device id, for IP-mode fallback
    std::map<std::string, Pairing> pairings;         // endpoint key -> peer endpoint
    std::map<std::string, std::string> idByHostKey;  // host endpoint key -> device id
};

Clock::time_point now() {
    return Clock::now();
}

// Fire-and-forget send: UV_UDP_PARTIAL-ish semantics are fine here because a
// dropped relay packet is indistinguishable from ordinary network loss, which
// the TypeFast protocol already recovers from. try_send does not queue, so a
// congested kernel buffer drops instead of adding relay-side latency.
void sendTo(Server& srv, const uint8_t* data, size_t size, const sockaddr* dest) {
    uv_buf_t buf = uv_buf_init(reinterpret_cast<char*>(const_cast<uint8_t*>(data)), static_cast<unsigned>(size));
    uv_udp_try_send(&srv.socket, &buf, 1, dest);
}

void sweep(uv_timer_t* timer) {
    auto& srv = *static_cast<Server*>(timer->data);
    const auto t = now();
    for (auto it = srv.hostsById.begin(); it != srv.hostsById.end();) {
        if (t - it->second.lastSeen > kRegistrationTtl) {
            sockaddr* ep = reinterpret_cast<sockaddr*>(&it->second.endpoint);
            srv.idByHostKey.erase(endpointKey(ep));
            std::printf("registration expired: id %s\n", it->first.c_str());
            it = srv.hostsById.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.pairings.begin(); it != srv.pairings.end();) {
        if (t - it->second.lastActive > kPairingIdleTtl)
            it = srv.pairings.erase(it);
        else
            ++it;
    }
}

void onAlloc(uv_handle_t*, size_t suggested, uv_buf_t* buf) {
    // Backing store lives in the receive callback's frame; large enough for any
    // TypeFast datagram (1400 bytes) plus control messages.
    static thread_local std::array<char, 2048> storage;
    buf->base = storage.data();
    buf->len = static_cast<unsigned>(storage.size());
    (void)suggested;
}

void onRecv(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* from, unsigned) {
    auto& srv = *static_cast<Server*>(handle->data);
    if (nread <= 0 || !from)
        return;
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    const auto size = static_cast<size_t>(nread);
    const auto t = now();
    const std::string fromKey = endpointKey(from);

    if (tf::relay::isControl(data, size)) {
        const auto type = static_cast<tf::relay::Type>(data[4]);
        if (type == tf::relay::Type::Register && size >= tf::relay::kRegisterSize) {
            std::string id(reinterpret_cast<const char*>(data) + 5, tf::relay::kIdSize);
            std::string pin(reinterpret_cast<const char*>(data) + 5 + tf::relay::kIdSize, tf::relay::kPinSize);
            if (!tf::relay::validId(id.c_str())) {
                return;
            }
            uint8_t ack[8];
            auto it = srv.hostsById.find(id);
            if (it != srv.hostsById.end()) {
                // A live registration owned by a different endpoint means another
                // machine actively uses this id: reject so the newcomer eventually
                // picks a fresh one. A stale entry (the owner rebooted and its
                // heartbeats stopped) is handed over silently instead.
                sockaddr* existing = reinterpret_cast<sockaddr*>(&it->second.endpoint);
                const bool sameEndpoint = endpointKey(existing) == fromKey;
                if (!sameEndpoint && t - it->second.lastSeen < std::chrono::seconds(10)) {
                    sendTo(srv, ack, tf::relay::writeRegisterAck(ack, tf::relay::Status::IdCollision), from);
                    return;
                }
            }
            if (srv.hostsById.size() < kMaxRegistrations || it != srv.hostsById.end()) {
                auto& reg = srv.hostsById[id];
                const bool isNew = reg.lastSeen == Clock::time_point{};
                if (!isNew) {
                    sockaddr* existing = reinterpret_cast<sockaddr*>(&reg.endpoint);
                    srv.idByHostKey.erase(endpointKey(existing));
                }
                std::memcpy(&reg.endpoint, from, endpointLen(from));
                reg.lastSeen = t;
                srv.idByHostKey[fromKey] = id;
                srv.idByPin[pin] = id;
                if (isNew)
                    std::printf("registered id %s at %s\n", id.c_str(), endpointText(from).c_str());
            }
            sendTo(srv, ack, tf::relay::writeRegisterAck(ack, tf::relay::Status::Ok), from);
        } else if ((type == tf::relay::Type::LookupId && size >= tf::relay::kLookupIdSize) ||
                   (type == tf::relay::Type::LookupPin && size >= tf::relay::kLookupPinSize)) {
            std::string id;
            if (type == tf::relay::Type::LookupId) {
                id.assign(reinterpret_cast<const char*>(data) + 5, tf::relay::kIdSize);
            } else {
                const std::string pin(reinterpret_cast<const char*>(data) + 5, tf::relay::kPinSize);
                auto pinIt = srv.idByPin.find(pin);
                if (pinIt != srv.idByPin.end())
                    id = pinIt->second;
            }
            uint8_t reply[8];
            auto it = srv.hostsById.find(id);
            if (it != srv.hostsById.end() && t - it->second.lastSeen <= kRegistrationTtl) {
                // Pair in both directions; a fresh lookup replaces any stale pairing.
                Pairing toHost{}, toClient{};
                toHost.peer = it->second.endpoint;
                toHost.lastActive = t;
                std::memcpy(&toClient.peer, from, endpointLen(from));
                toClient.lastActive = t;
                srv.pairings[fromKey] = toHost;
                sockaddr* hostEp = reinterpret_cast<sockaddr*>(&it->second.endpoint);
                srv.pairings[endpointKey(hostEp)] = toClient;
                sendTo(srv, reply, tf::relay::writeLookupReply(reply, tf::relay::Status::Ok), from);
                // Tell both sides each others public endpoint so they can try
                // UDP hole punching; the relay keeps forwarding in parallel, so
                // a failed punch costs nothing.
                const auto sendPeerInfo = [&](const sockaddr* dest, const sockaddr* peer) {
                    if (peer->sa_family != AF_INET || dest->sa_family != AF_INET)
                        return;
                    const auto* p = reinterpret_cast<const sockaddr_in*>(peer);
                    uint8_t msg[16];
                    const size_t n = tf::relay::writePeerInfo(msg, reinterpret_cast<const uint8_t*>(&p->sin_addr),
                                                              reinterpret_cast<const uint8_t*>(&p->sin_port));
                    sendTo(srv, msg, n, dest);
                };
                sendPeerInfo(from, hostEp);
                sendPeerInfo(hostEp, from);
                std::printf("paired %s with id %s host %s\n", endpointText(from).c_str(), id.c_str(),
                            endpointText(hostEp).c_str());
            } else {
                sendTo(srv, reply, tf::relay::writeLookupReply(reply, tf::relay::Status::NotFound), from);
                std::printf("lookup miss: id %s from %s\n", id.c_str(), endpointText(from).c_str());
            }
        }
        return;
    }

    // Opaque TypeFast traffic: forward to the paired peer verbatim.
    auto it = srv.pairings.find(fromKey);
    if (it != srv.pairings.end()) {
        it->second.lastActive = t;
        sendTo(srv, data, size, reinterpret_cast<const sockaddr*>(&it->second.peer));
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    uint16_t port = tf::relay::kDefaultPort;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
    }

    Server srv;
    uv_udp_init(uv_default_loop(), &srv.socket);
    srv.socket.data = &srv;

    // TypeFast endpoints are IPv4-only (Endpoint holds a uint32 address), so a
    // plain IPv4 bind covers every client the protocol can express.
    sockaddr_in addr4{};
    uv_ip4_addr("0.0.0.0", port, &addr4);
    if (uv_udp_bind(&srv.socket, reinterpret_cast<const sockaddr*>(&addr4), 0) != 0) {
        std::fprintf(stderr, "bind UDP %u failed\n", port);
        return 1;
    }
    std::printf("tf_relay listening on UDP %u\n", port);

    // Video bursts (keyframe fragments) are highly concentrated in time; the
    // default socket buffers drop them even on loopback.
    int bufSize = 8 * 1024 * 1024;
    uv_recv_buffer_size(reinterpret_cast<uv_handle_t*>(&srv.socket), &bufSize);
    uv_send_buffer_size(reinterpret_cast<uv_handle_t*>(&srv.socket), &bufSize);

    uv_udp_recv_start(&srv.socket, onAlloc, onRecv);

    uv_timer_init(uv_default_loop(), &srv.sweepTimer);
    srv.sweepTimer.data = &srv;
    uv_timer_start(&srv.sweepTimer, sweep, 5000, 5000);

    return uv_run(uv_default_loop(), UV_RUN_DEFAULT);
}
