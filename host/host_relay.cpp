// Relay-facing glue: everything that talks to the master and the forwarder,
// plus the small RelayHost overrides that connect it to the session.

#include "host_relay.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "host_network_impl.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "remoteflash/relay_auth.h"

RelayLink::RelayLink(UvSocket& sock, RelayHost& host, const HostIdentity& identity, std::string deviceId,
                     std::optional<Endpoint> relayEp, bool forceRelay, std::string relayKey,
                     std::vector<uint8_t> accountCert, Passwords& passwords)
    : sock(sock),
      host(host),
      identity(identity),
      deviceId(std::move(deviceId)),
      relayEp(std::move(relayEp)),
      forceRelay(forceRelay),
      relayKey(std::move(relayKey)),
      accountCert(std::move(accountCert)),
      passwords(passwords) {}

void RelayLink::start(uint64_t nowUs) {
    if (relayEp && !forceRelay)
        natProbe.start(*relayEp, nowUs);
}

void RelayLink::pump(uint64_t now) {
    if (natProbe.started() && !natProbe.done()) {
        Endpoint dest[2];
        uint8_t probes[2][remoteflash::relay::kNatProbeSize];
        if (const int count = natProbe.poll(now, dest, probes))
            for (int i = 0; i < count; ++i)
                sock.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
    }
    if (natProbe.done() && !natTypeLogged) {
        natTypeLogged = true;
        remoteflash::log::info("nat type: %s\n", natTypeName(natProbe.type()));
    }
    ensureMasterTcp();
    sendRegistration();
    sendPunch();
    sendBind();
}

bool RelayLink::consumeProbe(const Endpoint& from, const uint8_t* data, size_t n) {
    return relayEp && from.ip == relayEp->ip && natProbe.feed(from, data, n);
}

bool RelayLink::consumeControl(const Endpoint& from, const uint8_t* data, size_t n) {
    if (n < 5 || !relayEp || !(from == *relayEp) || !remoteflash::relay::isControl(data, n))
        return false;
    handleControl(data, n);
    return true;
}

bool RelayLink::blockedSource(const Endpoint& from) const {
    if (!forceRelay || !relayEp)
        return false;
    if (forwarderEp && from == *forwarderEp)
        return false;
    for (const auto& ep : allowedForwarders)
        if (from == ep)
            return false;
    return true;
}

void RelayLink::shutdown() {
    if (masterTcp) {
        auto conn = masterTcp;
        masterTcp.reset();
        conn->close();
    }
}

void RelayLink::handleControl(const uint8_t* data, size_t n) {
    remoteflash::relay::PairOfferView offer;
    if (remoteflash::relay::readPairOffer(data, n, offer)) {
        acceptPairOffer(offer.token, offer.tokenMac, remoteflash::endpointFromWire(offer.fwdIpNbo, offer.fwdPortNbo),
                        false);
        return;
    }
    remoteflash::relay::PeerInfoView peer;
    if (!forceRelay && remoteflash::relay::readPeerInfo(data, n, peer)) {
        const Endpoint ep = remoteflash::endpointFromWire(peer.ipNbo, peer.portNbo);
        const uint64_t until = nowUs() + 10'000'000;
        bool updated = false;
        for (auto& p : punches) {
            if (p.ep == ep) {
                p.untilUs = until;
                p.lastPunchUs = 0;
                updated = true;
                break;
            }
        }
        if (!updated) {
            constexpr size_t kMaxPunchTargets = 8;
            if (punches.size() >= kMaxPunchTargets)
                punches.erase(punches.begin());
            punches.push_back({ep, until, 0});
        }
        remoteflash::log::info("hole punching towards %s\n", ep.toString().c_str());
        return;
    }
    if (n != remoteflash::relay::kRegisterAckSize ||
        static_cast<remoteflash::relay::Type>(data[4]) != remoteflash::relay::Type::RegisterAck)
        return;
    handleRegisterAck(static_cast<remoteflash::relay::Status>(data[5]));
}

void RelayLink::handleMasterRecord(const uint8_t* rec, size_t n) {
    remoteflash::relay::PairOfferView offer;
    if (remoteflash::relay::readPairOffer(rec, n, offer)) {
        acceptPairOffer(offer.token, offer.tokenMac, remoteflash::endpointFromWire(offer.fwdIpNbo, offer.fwdPortNbo),
                        true);
        return;
    }
    if (n == remoteflash::relay::kRegisterAckSize && remoteflash::relay::isControl(rec, n) &&
        static_cast<remoteflash::relay::Type>(rec[4]) == remoteflash::relay::Type::RegisterAck)
        handleRegisterAck(static_cast<remoteflash::relay::Status>(rec[5]));
}

void RelayLink::acceptPairOffer(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd, bool tcp) {
    // An active session no longer defers a new pairing offer: a standby TCP
    // path is exactly what lets the client compare transports and switch
    // without a new rendezvous.
    remoteflash::log::info("pair offer (%s) via %s\n", tcp ? "tcp" : "udp", fwd.toString().c_str());
    if (!tcp) {
        // The UDP forwarder maps the host's single UDP socket endpoint to one
        // binding token at a time. Sending a second Bind to the same forwarder
        // while an active UDP path is already using it would hijack the first
        // client's traffic; the new client still has direct/hole-punch and TCP
        // relay paths available.
        if (host.udpForwarderBusy(fwd)) {
            remoteflash::log::info("udp forwarder %s already in use by an active path; keeping existing binding\n",
                                   fwd.toString().c_str());
            return;
        }
        std::memcpy(pairToken, token, remoteflash::relay::kTokenSize);
        hasPairMac = mac != nullptr;
        if (hasPairMac)
            std::memcpy(pairMac, mac, remoteflash::relay::kRelayTokenMacSize);
        forwarderEp = fwd;
        if (std::find(allowedForwarders.begin(), allowedForwarders.end(), fwd) == allowedForwarders.end()) {
            if (allowedForwarders.size() >= 16)
                allowedForwarders.erase(allowedForwarders.begin());
            allowedForwarders.push_back(fwd);
        }
        pairOfferUs = nowUs();
        lastBindUs = 0;
        remoteflash::log::info("paired via udp forwarder %s\n", fwd.toString().c_str());
    }
    host.forwarderPaired(token, mac, fwd, tcp);
}

void RelayLink::sendBind() {
    if (!forwarderEp)
        return;
    const uint64_t now = nowUs();
    // The relay slot must stay warm while any live path uses the forwarder,
    // not just while the session runs on it: it is a measured standby.
    const bool relayPathAlive = host.udpPathAlive(*forwarderEp);
    if (now - pairOfferUs >= 30'000'000 && !relayPathAlive)
        return;
    if (now - lastBindUs < 2'000'000)
        return;
    lastBindUs = now;
    uint8_t msg[64];
    const size_t n = remoteflash::relay::writeBind(msg, pairToken, hasPairMac ? pairMac : nullptr);
    sock.send(*forwarderEp, {msg, n});
}

void RelayLink::sendPunch() {
    if (punches.empty())
        return;
    const uint64_t now = nowUs();
    for (auto it = punches.begin(); it != punches.end();) {
        if (now > it->untilUs) {
            it = punches.erase(it);
            continue;
        }
        if (now - it->lastPunchUs >= 500'000) {
            it->lastPunchUs = now;
            uint8_t msg[8];
            const size_t n = remoteflash::relay::writePunch(msg);
            sock.send(it->ep, {msg, n});
        }
        ++it;
    }
}

size_t RelayLink::writeRegistration(std::span<uint8_t> out) {
    namespace relay = remoteflash::relay;
    size_t n = relay::writeRegister(out.data(), deviceId.c_str(), identity.pk);
    if (!accountCert.empty()) {
        if (accountCert.size() != relay::kDeviceCertSize ||
            out.size() < relay::kRegisterAccountSize + relay::kRegisterProofSize)
            return 0;
        n = relay::appendAccountAuth(out.data(), n, accountCert.data(), accountCert.size());
        randombytes_buf(out.data() + n, relay::kRegisterProofNonceSize);
        n += relay::kRegisterProofNonceSize;
        if (!identitySign(out.data() + n, out.first(n), identity.sk))
            return 0;
        return n + kIdentitySignatureSize;
    }
    if (!relayKey.empty())
        n = relay::appendAccessKeyAuth(out.data(), n, relayKey);
    return n;
}

void RelayLink::sendRegistration() {
    const uint64_t now = nowUs();
    if (now - lastDailyCheckUs >= 60'000'000) {
        lastDailyCheckUs = now;
        if (const std::string rotated = passwords.rotateTempIfStale(); !rotated.empty()) {
            remoteflash::log::consoleOnly("access password: %s", rotated.c_str());
            remoteflash::log::event("password", rotated.c_str());
        }
    }
    if (!relayEp || !identity.valid)
        return;
    if (now - lastRegisterUs >= 10'000'000) {
        lastRegisterUs = now;
        uint8_t msg[remoteflash::relay::kRegisterAccountSize + remoteflash::relay::kRegisterProofSize];
        if (const size_t n = writeRegistration(msg))
            sock.send(*relayEp, {msg, n});
    }
    if (masterReady && masterTcp && now - lastTcpRegisterUs >= 10'000'000) {
        lastTcpRegisterUs = now;
        uint8_t msg[remoteflash::relay::kRegisterAccountSize + remoteflash::relay::kRegisterProofSize];
        if (const size_t n = writeRegistration(msg))
            masterTcp->sendRecord({msg, n});
    }
}

void RelayLink::handleRegisterAck(remoteflash::relay::Status status) {
    // Registration replies are advisory until the master transport authenticates them.
    using Status = remoteflash::relay::Status;
    if (lastRegisterStatus == status)
        return;
    switch (status) {
    case Status::IdCollision:
        remoteflash::log::warn("master reported a device ID collision; retrying registration\n");
        break;
    case Status::Unauthorized:
        remoteflash::log::error("master rejected the relay credential; verify the relay key or device enrollment\n");
        remoteflash::log::event("relay", "unauthorized");
        break;
    case Status::IdMismatch:
        remoteflash::log::error("device id is bound to another host identity on the master\n");
        remoteflash::log::event("relay", "id-mismatch");
        break;
    case Status::Ok: remoteflash::log::event("relay", "registered"); break;
    default: return;
    }
    lastRegisterStatus = status;
}

void RelayLink::ensureMasterTcp() {
    if (!relayEp || !identity.valid || masterTcp)
        return;
    const uint64_t now = nowUs();
    if (now < masterRetryUs)
        return;
    auto conn = std::make_shared<TcpConn>();
    masterTcp = conn;
    const Endpoint dest = *relayEp;
    const bool ok = conn->start(
        dest,
        [this, conn] {
            sock.post([this, conn] {
                if (host.shuttingDown())
                    return;
                if (masterTcp != conn)
                    return;
                masterReady = true;
                lastTcpRegisterUs = 0;
                remoteflash::log::info("registered with master over tcp\n");
            });
        },
        [this, conn](const uint8_t* rec, size_t n) {
            std::vector<uint8_t> copy(rec, rec + n);
            sock.post([this, conn, copy = std::move(copy)] {
                if (host.shuttingDown())
                    return;
                if (masterTcp == conn)
                    handleMasterRecord(copy.data(), copy.size());
            });
        },
        [this, conn] {
            sock.post([this, conn] {
                if (host.shuttingDown()) {
                    conn->close();
                    return;
                }
                masterReady = false;
                if (masterTcp == conn)
                    masterTcp.reset();
                conn->close();
                masterRetryUs = nowUs() + 2'000'000;
            });
        });
    if (!ok) {
        masterTcp.reset();
        masterRetryUs = now + 2'000'000;
    }
}

// ------------------------------------------------------------------
// RelayHost: the session side of the relay contract
// ------------------------------------------------------------------
void HostNetwork::forwarderPaired(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd, bool tcp) {
    if (!tcp)
        return;  // the UDP path appears with the client's first forwarded datagram
    // Cap idle TCP candidates without disturbing other clients' active or
    // standby TCP connections.
    constexpr size_t kMaxTcpPaths = 32;
    size_t tcpPaths = 0;
    HostPath* disposableUnenc = nullptr;
    HostPath* disposableStandby = nullptr;
    for (auto& other : paths) {
        if (other->drop || other->kind != HostPath::Kind::Tcp)
            continue;
        ++tcpPaths;
        if (!other->isActive()) {
            if (!other->ch.encrypted && (!disposableUnenc || other->lastValidUs < disposableUnenc->lastValidUs))
                disposableUnenc = other.get();
            if (!disposableStandby || other->lastValidUs < disposableStandby->lastValidUs)
                disposableStandby = other.get();
        }
    }
    if (tcpPaths >= kMaxTcpPaths) {
        HostPath* victim = disposableUnenc ? disposableUnenc : disposableStandby;
        if (!victim)
            return;
        dropPath(*victim, "tcp candidate evicted");
    }
    auto path = std::make_shared<HostPath>();
    path->id = nextPathId++;
    path->kind = HostPath::Kind::Tcp;
    path->udp = fwd;
    path->peerIp = fwd.ip;
    path->createdAtUs = nowUs();
    path->lastValidUs = path->createdAtUs;
    std::memcpy(path->bindToken, token, remoteflash::relay::kTokenSize);
    path->hasBindMac = mac != nullptr;
    if (path->hasBindMac)
        std::memcpy(path->bindMac, mac, remoteflash::relay::kRelayTokenMacSize);
    auto conn = std::make_shared<TcpConn>();
    path->tcp = conn;
    paths.push_back(path);
    std::weak_ptr<HostPath> weak = path;
    const bool ok = conn->start(
        fwd,
        [this, weak, conn, fwd] {
            sock.post([this, weak, conn, fwd] {
                if (shuttingDown())
                    return;
                auto p = weak.lock();
                if (!p || p->drop || p->tcp != conn)
                    return;
                uint8_t b[64];
                const size_t bn = remoteflash::relay::writeBind(b, p->bindToken, p->hasBindMac ? p->bindMac : nullptr);
                conn->sendRecord({b, bn}, /*priority=*/true);
                remoteflash::log::info("tcp candidate %llu bound to forwarder %s\n",
                                       static_cast<unsigned long long>(p->id), fwd.toString().c_str());
            });
        },
        [this, weak](const uint8_t* rec, size_t rn) {
            std::vector<uint8_t> copy(rec, rec + rn);
            sock.post([this, weak, copy = std::move(copy)] {
                if (shuttingDown())
                    return;
                if (auto p = weak.lock(); p && !p->drop)
                    handleSessionRecord(*p, copy.data(), copy.size(), nullptr);
            });
        },
        [this, weak, conn] {
            sock.post([this, weak, conn] {
                if (shuttingDown()) {
                    conn->close();
                    return;
                }
                auto p = weak.lock();
                if (p && p->tcp == conn)
                    dropPath(*p, "tcp connection closed");
                else
                    conn->close();
            });
        });
    if (!ok) {
        path->drop = true;
        remoteflash::log::warn("cannot dial tcp forwarder %s\n", fwd.toString().c_str());
    }
}

bool HostNetwork::udpPathAlive(const Endpoint& forwarder) {
    for (const auto& p : paths)
        if (!p->drop && p->kind == HostPath::Kind::Udp && p->udp == forwarder)
            return true;
    return false;
}

bool HostNetwork::udpForwarderBusy(const Endpoint& forwarder) {
    for (const auto& p : paths)
        if (!p->drop && p->isActive() && p->kind == HostPath::Kind::Udp && p->udp == forwarder)
            return true;
    return false;
}

bool HostNetwork::sessionActive() {
    return !sessions.empty();
}

bool HostNetwork::shuttingDown() const {
    return shutdownRequested.load();
}
