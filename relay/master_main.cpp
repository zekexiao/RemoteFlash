// remoteflash_master: discovery server for remoteflash.
//
// Owns the host registry (transport, device id -> registration), the forwarder
// liveness tables (fed by ForwarderHello heartbeats) and pairing coordination.
// It never touches video traffic: on a successful lookup it mints a random
// pairing token, tells the client which forwarder to use (LookupReply) and
// pushes the same instructions to the host (PairOffer). Both endpoints then
// present the token to the forwarder themselves, so this server stays tiny and
// bandwidth-free no matter how much video flows.
//
// v3 runs the identical service on UDP and TCP at the same port. The two
// registries are strictly separated: a TCP lookup only ever pairs with a
// TCP-registered host and a TCP-registered forwarder, which is what makes
// UDP-blocked networks work. TCP registrations die with their connection.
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
using relayd::TcpStream;

constexpr auto kRegistrationTtl = std::chrono::seconds(35);
constexpr auto kForwarderTtl = std::chrono::seconds(20);
constexpr size_t kMaxRegistrations = 4096;
// Per-source-IP control datagram budget. Legitimate traffic is tiny (one
// register per 10 s per host, one lookup per 2 s while pairing), so even a
// large corporate NAT sharing one public IP stays far below this; the limit
// exists purely to keep floods from burning CPU and filling the tables.
constexpr int kMaxControlPerIpPerWindow = 60;
constexpr auto kControlWindow = std::chrono::seconds(1);
// TCP connections get the same spirit: records per second per connection,
// far above the handful-per-second legitimate cadence.
constexpr int kMaxTcpRecordsPerSecond = 128;

struct Registration {
    sockaddr_storage endpoint{};
    Clock::time_point lastSeen{};
    uint8_t hostKey[remoteflash::relay::kIdentityKeySize] = {};
};

struct TcpRegistration {
    TcpStream* conn = nullptr;
    std::string id;
    uint8_t hostKey[remoteflash::relay::kIdentityKeySize] = {};
    Clock::time_point lastSeen{};
};

struct Forwarder {
    sockaddr_in endpoint{};  // data-plane address handed out to endpoints
    Clock::time_point lastSeen{};
};

struct TcpForwarder {
    TcpStream* conn = nullptr;
    sockaddr_in endpoint{};
    Clock::time_point lastSeen{};
};

// Per-connection rate state; lives as long as the TcpStream.
struct TcpConnState {
    int records = 0;
    Clock::time_point windowStart{};
    std::string registeredId;  // one device id per registration connection
};

struct Server {
    uv_udp_t socket{};
    uv_udp_t probeSocket{};  // port+2: NAT behavior probing (second source endpoint)
    bool probeActive = false;
    uv_tcp_t tcpServer{};
    bool tcpActive = false;
    uv_timer_t sweepTimer{};
    std::string forwarderSecret;                     // empty: open registration
    std::map<std::string, Registration> hostsUdp;    // device id -> UDP registration
    std::map<std::string, TcpRegistration> hostsTcp; // device id -> TCP registration
    std::map<std::string, Forwarder> fwdUdp;         // endpoint key -> forwarder
    std::map<std::string, TcpForwarder> fwdTcp;      // endpoint text -> TCP forwarder
    size_t nextFwdUdp = 0;                           // round-robin cursors
    size_t nextFwdTcp = 0;
    std::map<std::string, std::pair<int, Clock::time_point>> controlByIp;  // UDP rate limiter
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
    for (auto it = srv.hostsUdp.begin(); it != srv.hostsUdp.end();) {
        if (t - it->second.lastSeen > kRegistrationTtl) {
            std::printf("udp registration expired: id %s\n", it->first.c_str());
            it = srv.hostsUdp.erase(it);
        } else {
            ++it;
        }
    }
    // TCP entries normally die with their connections; the TTL sweep is the
    // belt for half-open connections the OS has not reported yet.
    for (auto it = srv.hostsTcp.begin(); it != srv.hostsTcp.end();) {
        if (t - it->second.lastSeen > kRegistrationTtl) {
            std::printf("tcp registration expired: id %s\n", it->first.c_str());
            relayd::tcpClose(*it->second.conn);
            it = srv.hostsTcp.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.fwdUdp.begin(); it != srv.fwdUdp.end();) {
        if (t - it->second.lastSeen > kForwarderTtl) {
            std::printf("udp forwarder expired: %s\n",
                        endpointText(reinterpret_cast<const sockaddr*>(&it->second.endpoint)).c_str());
            it = srv.fwdUdp.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = srv.fwdTcp.begin(); it != srv.fwdTcp.end();) {
        if (t - it->second.lastSeen > kForwarderTtl) {
            std::printf("tcp forwarder expired: %s\n",
                        endpointText(reinterpret_cast<const sockaddr*>(&it->second.endpoint)).c_str());
            relayd::tcpClose(*it->second.conn);
            it = srv.fwdTcp.erase(it);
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

// Parse a ForwarderHello body into the advertised endpoint. Returns false on
// missing advertise data; fromIp supplies the address when not advertised.
bool helloEndpoint(const uint8_t* data, size_t size, const sockaddr* from, sockaddr_in* out) {
    if (size < remoteflash::relay::kForwarderHelloSize || from->sa_family != AF_INET)
        return false;
    const auto* a = reinterpret_cast<const sockaddr_in*>(from);
    uint32_t advertiseNbo = 0;
    std::memcpy(&advertiseNbo, data + 7, 4);
    out->sin_family = AF_INET;
    if (advertiseNbo != 0)
        std::memcpy(&out->sin_addr, data + 7, 4);
    else
        out->sin_addr = a->sin_addr;
    std::memcpy(&out->sin_port, data + 5, 2);
    return true;
}

void onForwarderHello(Server& srv, const uint8_t* data, size_t size, const sockaddr* from) {
    if (from->sa_family != AF_INET || size < remoteflash::relay::kForwarderHelloSize)
        return;
    if (!relayd::verifyForwarderHello(data, size, srv.forwarderSecret)) {
        std::printf("rejected unauthenticated forwarder hello from %s\n", endpointText(from).c_str());
        return;
    }
    sockaddr_in ep{};
    if (!helloEndpoint(data, size, from, &ep))
        return;
    const std::string key = endpointText(reinterpret_cast<const sockaddr*>(&ep));
    auto& fwd = srv.fwdUdp[key];
    const bool isNew = fwd.lastSeen == Clock::time_point{};
    fwd.endpoint = ep;
    fwd.lastSeen = now();
    if (isNew)
        std::printf("udp forwarder joined: %s\n", key.c_str());
}

void onRegister(Server& srv, const uint8_t* data, size_t size, const sockaddr* from) {
    if (size < remoteflash::relay::kRegisterSize)
        return;
    const auto t = now();
    std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    if (!remoteflash::relay::validId(id.c_str()))
        return;
    uint8_t ack[8];
    auto it = srv.hostsUdp.find(id);
    if (it != srv.hostsUdp.end()) {
        // A live registration owned by a different endpoint means another
        // machine actively uses this id: reject so the newcomer eventually
        // picks a fresh one. A stale entry (the owner rebooted and its
        // heartbeats stopped) is handed over silently instead.
        sockaddr* existing = reinterpret_cast<sockaddr*>(&it->second.endpoint);
        const bool sameEndpoint = endpointKey(existing) == endpointKey(from);
        if (!sameEndpoint && t - it->second.lastSeen < std::chrono::seconds(10)) {
            relayd::sendTo(srv.socket, ack,
                           remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::IdCollision), from);
            return;
        }
    }
    if (srv.hostsUdp.size() < kMaxRegistrations || it != srv.hostsUdp.end()) {
        auto& reg = srv.hostsUdp[id];
        const bool isNew = reg.lastSeen == Clock::time_point{};
        std::memcpy(&reg.endpoint, from, endpointLen(from));
        reg.lastSeen = t;
        std::memcpy(reg.hostKey, data + 5 + remoteflash::relay::kIdSize, remoteflash::relay::kIdentityKeySize);
        if (isNew)
            std::printf("udp registered id %s at %s\n", id.c_str(), endpointText(from).c_str());
    }
    relayd::sendTo(srv.socket, ack, remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::Ok), from);
}

// Pick a live UDP forwarder round-robin. Returns false when none is registered.
bool pickForwarderUdp(Server& srv, sockaddr_in* out) {
    if (srv.fwdUdp.empty())
        return false;
    auto it = srv.fwdUdp.begin();
    std::advance(it, srv.nextFwdUdp % srv.fwdUdp.size());
    ++srv.nextFwdUdp;
    *out = it->second.endpoint;
    return true;
}

bool pickForwarderTcp(Server& srv, std::string* keyOut, TcpForwarder* fwdOut) {
    if (srv.fwdTcp.empty())
        return false;
    auto it = srv.fwdTcp.begin();
    std::advance(it, srv.nextFwdTcp % srv.fwdTcp.size());
    ++srv.nextFwdTcp;
    *keyOut = it->first;
    *fwdOut = it->second;
    return true;
}

void onLookup(Server& srv, const uint8_t* data, size_t size, const sockaddr* from) {
    const auto t = now();
    if (size < remoteflash::relay::kLookupIdSize)
        return;
    const std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    auto it = srv.hostsUdp.find(id);
    if (it == srv.hostsUdp.end() || t - it->second.lastSeen > kRegistrationTtl) {
        uint8_t reply[8];
        relayd::sendTo(srv.socket, reply, remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NotFound),
                       from);
        std::printf("udp lookup miss: id %s from %s\n", id.c_str(), endpointText(from).c_str());
        return;
    }

    sockaddr* hostEp = reinterpret_cast<sockaddr*>(&it->second.endpoint);
    sockaddr_in fwd{};
    if (!pickForwarderUdp(srv, &fwd)) {
        // The host is there but no forwarder can carry the traffic. The client
        // retries; a forwarder joining a few seconds later fixes it without any
        // state having been committed here.
        uint8_t reply[8];
        relayd::sendTo(srv.socket, reply,
                       remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NoForwarder), from);
        std::printf("udp lookup for id %s: no udp forwarder available\n", id.c_str());
        return;
    }

    uint8_t token[remoteflash::relay::kTokenSize];
    if (!relayd::randomBytes(token, sizeof(token))) {
        std::fprintf(stderr, "random token generation failed\n");
        return;
    }
    const auto* fwdIp = reinterpret_cast<const uint8_t*>(&fwd.sin_addr);
    const auto* fwdPort = reinterpret_cast<const uint8_t*>(&fwd.sin_port);

    // Client: token + forwarder + the host identity key (mandatory in v3: the
    // client requires a verifiable handshake signature).
    uint8_t reply[64];
    relayd::sendTo(srv.socket, reply,
                   remoteflash::relay::writeLookupReplyOk(reply, token, fwdIp, fwdPort, it->second.hostKey), from);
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
    std::printf("udp paired %s with id %s host %s via forwarder %s\n", endpointText(from).c_str(), id.c_str(),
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
        onRegister(srv, data, size, from);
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

// ---------------------------------------------------------------------------
// TCP plane
// ---------------------------------------------------------------------------

void tcpRegister(Server& srv, TcpStream& conn, const uint8_t* data, size_t size) {
    if (size < remoteflash::relay::kRegisterSize)
        return;
    const auto t = now();
    std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    if (!remoteflash::relay::validId(id.c_str()))
        return;
    uint8_t ack[8];
    auto& owner = *static_cast<TcpConnState*>(conn.owner);
    if (!owner.registeredId.empty() && owner.registeredId != id) {
        std::printf("tcp connection attempted a second id %s, closing\n", id.c_str());
        relayd::tcpClose(conn);
        return;
    }
    auto it = srv.hostsTcp.find(id);
    if (it == srv.hostsTcp.end() && srv.hostsTcp.size() >= kMaxRegistrations) {
        std::printf("tcp registration table full, rejecting id %s\n", id.c_str());
        relayd::tcpClose(conn);
        return;
    }
    if (it != srv.hostsTcp.end() && it->second.conn != &conn) {
        // Same rules as UDP: a live connection owned elsewhere rejects the
        // newcomer; a stale one is handed over silently. The newcomer's own
        // heartbeats keep its entry fresh, and connection close removes only
        // the entry that names the dying connection, so an old connection
        // closing after being replaced cannot clear the new registration.
        if (t - it->second.lastSeen < std::chrono::seconds(10)) {
            const size_t collisionLen =
                remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::IdCollision);
            relayd::tcpSend(conn, ack, collisionLen);
            return;
        }
        // Hand-over: the old connection's entry dies here; when that socket
        // later closes its onClosed handler sees the stored pointer differs
        // and leaves the new entry alone.
        srv.hostsTcp.erase(it);
    }
    auto& reg = srv.hostsTcp[id];
    const bool isNew = reg.conn == nullptr;
    reg.conn = &conn;
    reg.id = id;
    std::memcpy(reg.hostKey, data + 5 + remoteflash::relay::kIdSize, remoteflash::relay::kIdentityKeySize);
    reg.lastSeen = t;
    owner.registeredId = id;
    if (isNew) {
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        uv_tcp_getpeername(&conn.handle, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        std::printf("tcp registered id %s from %s\n", id.c_str(),
                    endpointText(reinterpret_cast<const sockaddr*>(&peer)).c_str());
    }
    const size_t ackLen = remoteflash::relay::writeRegisterAck(ack, remoteflash::relay::Status::Ok);
    relayd::tcpSend(conn, ack, ackLen);
}

void tcpForwarderHello(Server& srv, TcpStream& conn, const uint8_t* data, size_t size) {
    if (size < remoteflash::relay::kForwarderHelloSize)
        return;
    if (!relayd::verifyForwarderHello(data, size, srv.forwarderSecret)) {
        std::printf("rejected unauthenticated tcp forwarder hello\n");
        relayd::tcpClose(conn);
        return;
    }
    sockaddr_in peer{};
    int peerLen = sizeof(peer);
    if (uv_tcp_getpeername(&conn.handle, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
        return;
    sockaddr_in ep{};
    if (!helloEndpoint(data, size, reinterpret_cast<const sockaddr*>(&peer), &ep))
        return;
    const std::string key = endpointText(reinterpret_cast<const sockaddr*>(&ep));
    auto& fwd = srv.fwdTcp[key];
    const bool isNew = fwd.lastSeen == Clock::time_point{};
    fwd.conn = &conn;
    fwd.endpoint = ep;
    fwd.lastSeen = now();
    if (isNew)
        std::printf("tcp forwarder joined: %s\n", key.c_str());
}

void tcpLookup(Server& srv, TcpStream& conn, const uint8_t* data, size_t size) {
    const auto t = now();
    if (size < remoteflash::relay::kLookupIdSize)
        return;
    const std::string id(reinterpret_cast<const char*>(data) + 5, remoteflash::relay::kIdSize);
    uint8_t reply[96];
    auto it = srv.hostsTcp.find(id);
    if (it == srv.hostsTcp.end() || t - it->second.lastSeen > kRegistrationTtl) {
        const size_t n = remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NotFound);
        relayd::tcpSend(conn, reply, n);
        std::printf("tcp lookup miss: id %s\n", id.c_str());
        return;
    }
    std::string fwdKey;
    TcpForwarder fwd{};
    if (!pickForwarderTcp(srv, &fwdKey, &fwd)) {
        const size_t n = remoteflash::relay::writeLookupReply(reply, remoteflash::relay::Status::NoForwarder);
        relayd::tcpSend(conn, reply, n);
        std::printf("tcp lookup for id %s: no tcp forwarder available\n", id.c_str());
        return;
    }
    uint8_t token[remoteflash::relay::kTokenSize];
    if (!relayd::randomBytes(token, sizeof(token))) {
        std::fprintf(stderr, "random token generation failed\n");
        return;
    }
    const auto* fwdIp = reinterpret_cast<const uint8_t*>(&fwd.endpoint.sin_addr);
    const auto* fwdPort = reinterpret_cast<const uint8_t*>(&fwd.endpoint.sin_port);
    const size_t rn =
        remoteflash::relay::writeLookupReplyOk(reply, token, fwdIp, fwdPort, it->second.hostKey);
    relayd::tcpSend(conn, reply, rn);
    // PairOffer rides the host's registration connection - no NAT mapping to
    // keep open here, the connection itself is the channel.
    uint8_t offer[32];
    const size_t on = remoteflash::relay::writePairOffer(offer, token, fwdIp, fwdPort);
    relayd::tcpSend(*it->second.conn, offer, on);
    std::printf("tcp paired connection with id %s via forwarder %s\n", id.c_str(), fwdKey.c_str());
}

void onTcpRecord(TcpStream& conn, const uint8_t* rec, size_t n) {
    auto& srv = *static_cast<Server*>(conn.handle.loop->data);
    auto& st = *static_cast<TcpConnState*>(conn.owner);
    const auto t = now();
    if (t - st.windowStart > std::chrono::seconds(1)) {
        st.windowStart = t;
        st.records = 0;
    }
    if (++st.records > kMaxTcpRecordsPerSecond) {
        std::printf("tcp record flood on a control connection, closing\n");
        relayd::tcpClose(conn);
        return;
    }
    if (n < remoteflash::relay::kHeaderSize || !remoteflash::relay::isControl(rec, n)) {
        relayd::tcpClose(conn);  // non-control traffic on the control port is noise with intent
        return;
    }
    switch (static_cast<remoteflash::relay::Type>(rec[4])) {
    case remoteflash::relay::Type::Register:
        tcpRegister(srv, conn, rec, n);
        break;
    case remoteflash::relay::Type::LookupId:
        tcpLookup(srv, conn, rec, n);
        break;
    case remoteflash::relay::Type::ForwarderHello:
        tcpForwarderHello(srv, conn, rec, n);
        break;
    default:
        break;  // anything else (Bind, PeerInfo...) is forwarder-plane noise here
    }
}

// Closing a connection removes exactly the entries that name it: a replaced
// registration belongs to a live newer connection and must survive.
void onTcpClosed(TcpStream& conn) {
    auto& srv = *static_cast<Server*>(conn.handle.loop->data);
    for (auto it = srv.hostsTcp.begin(); it != srv.hostsTcp.end();) {
        if (it->second.conn == &conn)
            it = srv.hostsTcp.erase(it);
        else
            ++it;
    }
    for (auto it = srv.fwdTcp.begin(); it != srv.fwdTcp.end();) {
        if (it->second.conn == &conn)
            it = srv.fwdTcp.erase(it);
        else
            ++it;
    }
    delete static_cast<TcpConnState*>(conn.owner);
}

void onTcpIncoming(relayd::TcpStream& conn) {
    auto& srv = *static_cast<Server*>(uv_default_loop()->data);
    auto* st = new TcpConnState{0, now()};
    conn.owner = st;
    conn.onRecord = onTcpRecord;
    conn.onClosed = onTcpClosed;
    (void)srv;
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

    uv_loop_t* loop = uv_default_loop();
    loop->data = &srv;

    uv_udp_init(loop, &srv.socket);
    srv.socket.data = &srv;
    if (!relayd::startSocket(srv.socket, port, onRecv)) {
        std::fprintf(stderr, "bind UDP %u failed\n", port);
        return 1;
    }
    std::printf("remoteflash_master listening on UDP %u (discovery only)\n", port);

    // The TCP plane carries UDP-free deployments: the same discovery service,
    // record-framed. A failed TCP bind degrades to UDP-only, loudly.
    if (relayd::startTcpListener(srv.tcpServer, port, onTcpIncoming)) {
        srv.tcpActive = true;
        std::printf("remoteflash_master listening on TCP %u (registration/lookup)\n", port);
    } else {
        std::fprintf(stderr, "warning: cannot listen TCP %u, TCP rendezvous unavailable\n", port);
    }

    // NAT probing needs a second source endpoint; without it endpoints simply
    // classify as "unknown" and hole punching keeps its default behavior.
    uv_udp_init(loop, &srv.probeSocket);
    srv.probeSocket.data = &srv;
    srv.probeActive = relayd::startSocket(srv.probeSocket, port + remoteflash::relay::kNatProbePortOffset, onProbeRecv);
    if (srv.probeActive)
        std::printf("nat probe socket listening on UDP %u\n",
                    static_cast<unsigned>(port) + remoteflash::relay::kNatProbePortOffset);
    else
        std::fprintf(stderr, "warning: cannot bind UDP %u, NAT probing degraded\n",
                     static_cast<unsigned>(port) + remoteflash::relay::kNatProbePortOffset);

    uv_timer_init(loop, &srv.sweepTimer);
    srv.sweepTimer.data = &srv;
    uv_timer_start(&srv.sweepTimer, sweep, 5000, 5000);

    const int rc = uv_run(loop, UV_RUN_DEFAULT);
    if (srv.tcpActive)
        delete static_cast<std::function<void(relayd::TcpStream&)>*>(srv.tcpServer.data);
    return rc;
}
