// remoteflash_master: discovery server for remoteflash.
//
// Owns the host registry (device id -> endpoint), the forwarder liveness
// table (fed by ForwarderHello heartbeats) and pairing coordination. It never
// touches video traffic: on a successful lookup it mints a random pairing
// token, tells the client which forwarder to use (LookupReply) and pushes the
// same instructions to the host (PairOffer). Both endpoints then present the
// token to the forwarder themselves, so this server stays tiny and
// bandwidth-free no matter how much video flows.
//
// Portable across Windows and Linux; libuv abstracts the socket/event details.

#include <remoteflash/relay_protocol.h>

#include <uv.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "common.h"

namespace {

using Clock = std::chrono::steady_clock;
using relayd::endpointKey;
using relayd::endpointLen;
using relayd::endpointText;

constexpr auto kRegistrationTtl = std::chrono::seconds(35);
constexpr auto kForwarderTtl = std::chrono::seconds(20);
constexpr size_t kMaxRegistrations = 4096;
// Per-source-IP control datagram budget. Legitimate traffic is tiny (one
// register per 10 s per host, one lookup per 2 s while pairing), so even a
// large corporate NAT sharing one public IP stays far below this; the limit
// exists purely to keep floods from burning CPU and filling the tables.
constexpr int kMaxControlPerIpPerWindow = 60;
constexpr auto kControlWindow = std::chrono::seconds(1);

struct Registration {
    sockaddr_storage endpoint{};
    Clock::time_point lastSeen{};
    uint8_t hostKey[remoteflash::relay::kIdentityKeySize] = {};  // zero: legacy v1 registration
    bool hasKey = false;
};

struct Forwarder {
    sockaddr_in endpoint{};  // data-plane address handed out to endpoints
    Clock::time_point lastSeen{};
};

struct Server {
    uv_udp_t socket{};
    uv_udp_t probeSocket{};  // port+1: NAT behavior probing (second source endpoint)
    bool probeActive = false;
    uv_timer_t sweepTimer{};
    std::string forwarderSecret;                     // empty: open registration
    std::map<std::string, Registration> hostsById;   // device id (9 digits) -> registration
    std::map<std::string, Forwarder> forwarders;     // endpoint key -> forwarder
    size_t nextForwarder = 0;                        // round-robin cursor
    std::map<std::string, std::pair<int, Clock::time_point>> controlByIp;  // rate limiter state
};

// Fixed-window rate limit on control datagrams, keyed by source address only.
// Returns false when the datagram should be dropped silently.
bool controlAllowed(Server& srv, const sockaddr* from) {
    if (from->sa_family != AF_INET)
        return true;
    const std::string key(reinterpret_cast<const char*>(&reinterpret_cast<const sockaddr_in*>(from)->sin_addr), 4);
    const auto t = Clock::now();
    auto& e = srv.controlByIp[key];
    if (t - e.second > kControlWindow)
        e = {0, t};
    if (e.first >= kMaxControlPerIpPerWindow)
        return false;
    ++e.first;
    return true;
}

Clock::time_point now() {
    return Clock::now();
}

void sweep(uv_timer_t* timer) {
    auto& srv = *static_cast<Server*>(timer->data);
    const auto t = now();
    for (auto it = srv.hostsById.begin(); it != srv.hostsById.end();) {
        if (t - it->second.lastSeen > kRegistrationTtl) {
            std::printf("registration expired: id %s\n", it->first.c_str());
            it = srv.hostsById.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.forwarders.begin(); it != srv.forwarders.end();) {
        if (t - it->second.lastSeen > kForwarderTtl) {
            std::printf("forwarder expired: %s\n", endpointText(reinterpret_cast<const sockaddr*>(&it->second.endpoint)).c_str());
            it = srv.forwarders.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.controlByIp.begin(); it != srv.controlByIp.end();) {
        if (t - it->second.second > kControlWindow * 5)
            it = srv.controlByIp.erase(it);
        else
            ++it;
    }
}

// NAT behavior probe: answer from the socket the probe arrived on, echoing
// the cookie plus the observed source endpoint. A probe hitting the main
// socket additionally triggers a copy sent from the secondary socket - if
// that copy arrives at the endpoint at all, the NAT passed traffic from a
// source endpoint it had never sent to (endpoint-independent filtering).
void onNatProbe(Server& srv, const uint8_t* data, size_t size, const sockaddr* from, bool secondary) {
    if (size < remoteflash::relay::kNatProbeSize || from->sa_family != AF_INET)
        return;
    const auto* a = reinterpret_cast<const sockaddr_in*>(from);
    uint8_t reply[16];
    const size_t n = remoteflash::relay::writeNatReply(reply, data + 5, reinterpret_cast<const uint8_t*>(&a->sin_addr),
                                                       reinterpret_cast<const uint8_t*>(&a->sin_port));
    if (secondary && !srv.probeActive)
        return;
    relayd::sendTo(secondary ? srv.probeSocket : srv.socket, reply, n, from);
    if (!secondary && srv.probeActive)
        relayd::sendTo(srv.probeSocket, reply, n, from);
}

void onForwarderHello(Server& srv, const uint8_t* data, size_t size, const sockaddr* from) {
    if (from->sa_family != AF_INET || size < remoteflash::relay::kForwarderHelloSize)
        return;
    if (!relayd::verifyForwarderHello(data, size, srv.forwarderSecret)) {
        std::printf("rejected unauthenticated forwarder hello from %s\n", endpointText(from).c_str());
        return;
    }
    const auto* a = reinterpret_cast<const sockaddr_in*>(from);
    uint32_t advertiseNbo = 0;
    std::memcpy(&advertiseNbo, data + 7, 4);
    Forwarder fwd;
    fwd.endpoint.sin_family = AF_INET;
    if (advertiseNbo != 0)
        std::memcpy(&fwd.endpoint.sin_addr, data + 7, 4);
    else
        fwd.endpoint.sin_addr = a->sin_addr;
    std::memcpy(&fwd.endpoint.sin_port, data + 5, 2);
    const std::string key = endpointText(reinterpret_cast<const sockaddr*>(&fwd.endpoint));
    auto& slot = srv.forwarders[key];
    const bool isNew = slot.lastSeen == Clock::time_point{};
    slot.endpoint = fwd.endpoint;
    slot.lastSeen = now();
    if (isNew)
        std::printf("forwarder joined: %s\n", key.c_str());
}

void onRegister(Server& srv, const uint8_t* data, size_t size, const sockaddr* from, const std::string& fromKey) {
    if (size < remoteflash::relay::kRegisterSize)
        return;
    const auto t = now();
    std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    if (!remoteflash::relay::validId(id.c_str()))
        return;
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
            relayd::sendTo(srv.socket, ack, remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::IdCollision), from);
            return;
        }
    }
    if (srv.hostsById.size() < kMaxRegistrations || it != srv.hostsById.end()) {
        auto& reg = srv.hostsById[id];
        const bool isNew = reg.lastSeen == Clock::time_point{};
        std::memcpy(&reg.endpoint, from, endpointLen(from));
        reg.lastSeen = t;
        if (size >= remoteflash::relay::kRegisterV2Size) {
            std::memcpy(reg.hostKey, data + 5 + remoteflash::relay::kIdSize, remoteflash::relay::kIdentityKeySize);
            reg.hasKey = true;
        }
        if (isNew)
            std::printf("registered id %s at %s%s\n", id.c_str(), endpointText(from).c_str(),
                        reg.hasKey ? " (with identity key)" : "");
    }
    relayd::sendTo(srv.socket, ack, remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::Ok), from);
}

// Pick a live forwarder round-robin. Returns false when none is registered.
bool pickForwarder(Server& srv, sockaddr_in* out) {
    if (srv.forwarders.empty())
        return false;
    auto it = srv.forwarders.begin();
    std::advance(it, srv.nextForwarder % srv.forwarders.size());
    ++srv.nextForwarder;
    *out = it->second.endpoint;
    return true;
}

void onLookup(Server& srv, const uint8_t* data, size_t size, const sockaddr* from) {
    const auto t = now();
    if (size < remoteflash::relay::kLookupIdSize)
        return;
    const std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    auto it = srv.hostsById.find(id);
    if (it == srv.hostsById.end() || t - it->second.lastSeen > kRegistrationTtl) {
        uint8_t reply[8];
        relayd::sendTo(srv.socket, reply, remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NotFound), from);
        std::printf("lookup miss: id %s from %s\n", id.c_str(), endpointText(from).c_str());
        return;
    }

    sockaddr* hostEp = reinterpret_cast<sockaddr*>(&it->second.endpoint);
    sockaddr_in fwd{};
    if (!pickForwarder(srv, &fwd)) {
        // The host is there but no forwarder can carry the traffic. The client
        // retries; a forwarder joining a few seconds later fixes it without any
        // state having been committed here.
        uint8_t reply[8];
        relayd::sendTo(srv.socket, reply, remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NoForwarder), from);
        std::printf("lookup for id %s: no forwarder available\n", id.c_str());
        return;
    }

    uint8_t token[remoteflash::relay::kTokenSize];
    if (!relayd::randomBytes(token, sizeof(token))) {
        std::fprintf(stderr, "random token generation failed\n");
        return;
    }
    const auto* fwdIp = reinterpret_cast<const uint8_t*>(&fwd.sin_addr);
    const auto* fwdPort = reinterpret_cast<const uint8_t*>(&fwd.sin_port);

    // Client: token + forwarder + the host identity key, so it can bind,
    // start talking and verify the handshake signature. Legacy registrations
    // without a key pair as before, with a zeroed key the client treats as
    // unverifiable.
    uint8_t reply[64];
    relayd::sendTo(srv.socket, reply, remoteflash::relay::writeLookupReplyOkV2(reply, token, fwdIp, fwdPort, it->second.hostKey), from);
    // Host: same instructions, pushed over the registration channel whose NAT
    // mapping the heartbeats keep open.
    uint8_t offer[32];
    relayd::sendTo(srv.socket, offer, remoteflash::relay::writePairOffer(offer, token, fwdIp, fwdPort), hostEp);

    // Tell both sides each others public endpoint so they can try UDP hole
    // punching; the forwarder carries traffic in parallel, so a failed punch
    // costs nothing.
    const auto sendPeerInfo = [&](const sockaddr* dest, const sockaddr* peer) {
        if (peer->sa_family != AF_INET || dest->sa_family != AF_INET)
            return;
        const auto* p = reinterpret_cast<const sockaddr_in*>(peer);
        uint8_t msg[16];
        const size_t n = remoteflash::relay::writePeerInfo(msg, reinterpret_cast<const uint8_t*>(&p->sin_addr),
                                                  reinterpret_cast<const uint8_t*>(&p->sin_port));
        relayd::sendTo(srv.socket, msg, n, dest);
    };
    sendPeerInfo(from, hostEp);
    sendPeerInfo(hostEp, from);
    std::printf("paired %s with id %s host %s via forwarder %s\n", endpointText(from).c_str(), id.c_str(),
                endpointText(hostEp).c_str(), endpointText(reinterpret_cast<const sockaddr*>(&fwd)).c_str());
}

void onRecv(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* from, unsigned) {
    auto& srv = *static_cast<Server*>(handle->data);
    if (nread <= 0 || !from)
        return;
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    const auto size = static_cast<size_t>(nread);

    // The master is discovery-only: anything that is not a control datagram is
    // noise (misdirected video traffic belongs to the forwarders) and dropped.
    if (!remoteflash::relay::isControl(data, size))
        return;
    if (!controlAllowed(srv, from))
        return;
    const auto type = static_cast<remoteflash::relay::Type>(data[4]);
    switch (type) {
    case remoteflash::relay::Type::Register:
        onRegister(srv, data, size, from, endpointKey(from));
        break;
    case remoteflash::relay::Type::LookupId:
        onLookup(srv, data, size, from);
        break;
    case remoteflash::relay::Type::ForwarderHello:
        onForwarderHello(srv, data, size, from);
        break;
    case remoteflash::relay::Type::NatProbe:
        onNatProbe(srv, data, size, from, false);
        break;
    default:
        break;
    }
}

// The probe socket only ever answers NAT probes. Everything else is noise.
void onProbeRecv(uv_udp_t* handle, ssize_t nread, const uv_buf_t* buf, const sockaddr* from, unsigned) {
    auto& srv = *static_cast<Server*>(handle->data);
    if (nread <= 0 || !from)
        return;
    const auto* data = reinterpret_cast<const uint8_t*>(buf->base);
    const auto size = static_cast<size_t>(nread);
    if (!remoteflash::relay::isControl(data, size) ||
        static_cast<remoteflash::relay::Type>(data[4]) != remoteflash::relay::Type::NatProbe)
        return;
    onNatProbe(srv, data, size, from, true);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    uint16_t port = remoteflash::relay::kDefaultPort;
    Server srv;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc)
            port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--forwarder-secret") == 0 && i + 1 < argc)
            srv.forwarderSecret = argv[++i];
    }

    uv_udp_init(uv_default_loop(), &srv.socket);
    srv.socket.data = &srv;
    if (!relayd::startSocket(srv.socket, port, onRecv)) {
        std::fprintf(stderr, "bind UDP %u failed\n", port);
        return 1;
    }
    std::printf("remoteflash_master listening on UDP %u (discovery only)\n", port);

    // NAT probing needs a second source endpoint; without it endpoints simply
    // classify as "unknown" and hole punching keeps its default behavior.
    uv_udp_init(uv_default_loop(), &srv.probeSocket);
    srv.probeSocket.data = &srv;
    srv.probeActive = relayd::startSocket(srv.probeSocket, port + remoteflash::relay::kNatProbePortOffset, onProbeRecv);
    if (srv.probeActive)
        std::printf("nat probe socket listening on UDP %u\n", static_cast<unsigned>(port) + remoteflash::relay::kNatProbePortOffset);
    else
        std::fprintf(stderr, "warning: cannot bind UDP %u, NAT probing degraded\n", static_cast<unsigned>(port) + remoteflash::relay::kNatProbePortOffset);

    uv_timer_init(uv_default_loop(), &srv.sweepTimer);
    srv.sweepTimer.data = &srv;
    uv_timer_start(&srv.sweepTimer, sweep, 5000, 5000);

    return uv_run(uv_default_loop(), UV_RUN_DEFAULT);
}
