// Rendezvous: master lookups over UDP and TCP, pairing with the forwarder,
// hole punching, NAT probing and the TCP-plane candidates they produce.

#include <array>
#include <cstring>

#include "net_session.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "remoteflash/relay_auth.h"
#include "remoteflash/relay_protocol.h"

namespace remoteflash {

namespace {
// UDP gets a short head start: enough for a normal lookup + handshake, short
// enough that a UDP-throttled network does not spend two seconds waiting.
// The first proved candidate still wins, so this only adds a parallel path.
constexpr uint64_t kTcpRaceDelayUs = 600'000;
// Once TCP has been tried, retry the lookup at this cadence until one live
// TCP candidate exists (or UDP activates and the standby timer takes over).
constexpr uint64_t kTcpRetryUs = 2'000'000;
}  // namespace

void StreamClient::NetSession::pumpNatProbe(uint64_t now) {
    if (natProbe.started() && !natProbe.done() && !udpPathDead) {
        Endpoint dest[2];
        uint8_t probes[2][remoteflash::relay::kNatProbeSize];
        if (const int count = natProbe.poll(now, dest, probes))
            for (int i = 0; i < count; ++i)
                client.sock_.send(dest[i], {probes[i], remoteflash::relay::kNatProbeSize});
    }
    if (natProbe.done() && !natTypeLogged) {
        natTypeLogged = true;
        remoteflash::log::info("client: nat type: %s\n", natTypeName(natProbe.type()));
    }
}

void StreamClient::NetSession::pumpRendezvous(uint64_t now) {
    // UDP rendezvous cadence (id mode): retry until something activates.
    const bool openInFlight = pending && pending->kind == Xport::Udp && pending->proofed;
    if (client.idMode_ && client.relayEnabled_ && !udpPathDead && !active && !openInFlight) {
        const bool expired = udpLookupSentUs == 0 || now - udpLookupSentUs >= 2'000'000;
        const bool stalePair = udpPairedAtUs != 0 && now - udpPairedAtUs >= 5'000'000 && !anyUdpProofed();
        if (expired || stalePair) {
            uint8_t msg[256];
            size_t sz = remoteflash::relay::writeLookupId(msg, client.deviceId_.c_str());
            const std::vector<uint8_t> ticket = client.accountTicketSnapshot();
            if (!ticket.empty())
                sz = remoteflash::relay::appendAccountAuth(msg, sz, ticket.data(), ticket.size());
            else if (!client.relayKey_.empty())
                sz = remoteflash::relay::appendAccessKeyAuth(msg, sz, client.relayKey_);
            client.sock_.send(masterUdp, {msg, sz});
            udpLookupSentUs = now;
            if (firstLookupUs == 0)
                firstLookupUs = now;
            if (stalePair)
                udpPairedAtUs = 0;  // the fresh reply re-arms it
        }
        // Parallel TCP race: one lookup is enough to compare a TCP path while
        // UDP is still trying. A UDP path that proves later can still win.
        if (!tcpRaceTriggered && firstLookupUs != 0 && now - firstLookupUs >= kTcpRaceDelayUs && !anyUdpProofed()) {
            tcpRaceTriggered = true;
            tcpLookupNextUs = 0;
            remoteflash::log::info("client: no udp proof yet, starting tcp race\n");
        }
    }

    // TCP lookup scheduling: the initial race when UDP has no proof yet. While
    // a session is live, the standby warm-up below keeps one TCP path around.
    if (tcpPlaneEnabled && !tcpCandidateLive() && !active && tcpRaceTriggered && now >= tcpLookupNextUs) {
        tcpLookupNextUs = now + kTcpRetryUs;
        startTcpLookup();
    }

    // Master job watchdog (covers dial hangs without callbacks).
    for (auto it = masterJobs.begin(); it != masterJobs.end();) {
        if (now > (*it)->startedUs + 12'000'000) {
            auto conn = (*it)->conn;
            it = masterJobs.erase(it);
            if (conn)
                conn->close();
        } else {
            ++it;
        }
    }
}

// Shared LookupReply validation. Keeping the zero-key rejection and the
// TOFU pin decision in one place prevents UDP/TCP policy drift.
bool StreamClient::NetSession::decodeLookup(const uint8_t* buf, size_t n, LookupAnswer& out) {
    remoteflash::relay::LookupReplyView reply;
    if (!remoteflash::relay::readLookupReply(buf, n, reply))
        return false;
    if (reply.status == remoteflash::relay::Status::Unauthorized) {
        remoteflash::log::error(
            "client: master rejected the relay credential for id %s; check the relay key or sign in again\n",
            client.deviceId_.c_str());
        client.stats.failReason = kSessionFailAuth;
        client.run_ = false;
        return false;
    }
    if (reply.status != remoteflash::relay::Status::Ok)
        return false;  // NotFound / NoForwarder / malformed: retried on the lookup tick
    out.forwarder = endpointFromWire(reply.fwdIpNbo, reply.fwdPortNbo);
    out.token = reply.token;
    out.mac = reply.tokenMac;
    std::memcpy(out.hostKey.data(), reply.hostKey, out.hostKey.size());
    static const std::array<uint8_t, 32> zero{};
    if (out.hostKey == zero) {
        remoteflash::log::error(
            "client: master returned no host identity key for id %s "
            "(v3 requires one - upgrade the master)\n",
            client.deviceId_.c_str());
        client.stats.failReason = kSessionFailBadSignature;
        client.run_ = false;
        return false;
    }
    const std::optional<std::array<uint8_t, 32>> suppliedKey = out.hostKey;
    if (decideHostKey(pinnedHostKey, suppliedKey, expectedHostKey) == HostKeyDecision::Refuse) {
        remoteflash::log::error(
            "client: host identity key CHANGED for id %s - reinstalled host or "
            "compromised key supply; refusing to connect (delete %s to reset the pin)\n",
            client.deviceId_.c_str(), knownHosts.c_str());
        client.stats.failReason = kSessionFailHostKeyChanged;
        client.run_ = false;
        return false;
    }
    return true;
}

void StreamClient::NetSession::handleUdpLookupReply(const LookupAnswer& answer) {
    if (active)
        return;  // a late offer must not disturb the live session
    Candidate* udpCand = nullptr;
    for (auto& cand : cands)
        if (cand->kind == Xport::Udp && cand->relay && !cand->drop)
            udpCand = cand.get();  // latest wins: old ones age out by TTL
    if (!udpCand) {
        udpCand = makeCandidate(Xport::Udp).get();
        udpCand->relay = true;
    }
    const uint64_t now = nowUs();
    const bool tokenChanged =
        !udpCand->hasToken || std::memcmp(udpCand->bindToken, answer.token, remoteflash::relay::kTokenSize) != 0;
    const bool moved = udpCand->udp != answer.forwarder;
    std::memcpy(udpCand->bindToken, answer.token, remoteflash::relay::kTokenSize);
    udpCand->hasBindMac = answer.mac != nullptr;
    if (udpCand->hasBindMac)
        std::memcpy(udpCand->bindMac, answer.mac, remoteflash::relay::kRelayTokenMacSize);
    udpCand->hasToken = true;
    udpCand->udp = answer.forwarder;
    udpCand->bindEp = answer.forwarder;
    udpPairedAtUs = now;
    if (tokenChanged || moved) {
        // Fresh rendezvous epoch (initial pairing, or a NAT change that forced
        // a re-lookup): bind immediately and do not let the TTL retire it.
        udpCand->lastBindUs = 0;
        udpCand->createdAtUs = now;
        remoteflash::log::info("client: paired through udp forwarder %s\n", answer.forwarder.toString().c_str());
    }
}

bool StreamClient::NetSession::handleRelayDatagram(const Endpoint& from, const uint8_t* buf, size_t n) {
    if (client.relayEnabled_ && from.ip == masterUdp.ip && natProbe.feed(from, buf, n))
        return true;
    // Punch datagrams arrive straight from the host. Their source is the only
    // endpoint a symmetric host NAT lets us reach, so a direct candidate
    // follows the punch source (same IP only: a spoofed punch must not
    // redirect our hellos to an arbitrary address).
    if (!client.forceRelay_ && client.idMode_ && n >= remoteflash::relay::kPunchSize &&
        remoteflash::relay::isControl(buf, n) &&
        static_cast<remoteflash::relay::Type>(buf[4]) == remoteflash::relay::Type::Punch) {
        Candidate* direct = nullptr;
        for (auto& cand : cands)
            if (cand->kind == Xport::Udp && cand->direct && !cand->drop)
                direct = cand.get();
        if (direct && from.ip == direct->udp.ip && from != direct->udp) {
            direct->udp = from;
            remoteflash::log::info("client: direct path follows punch source %s\n", from.toString().c_str());
        }
        return true;
    }
    // Master rendezvous replies are plaintext pairing hints.
    if (client.relayEnabled_ && from == masterUdp && n >= remoteflash::relay::kHeaderSize + 1 &&
        remoteflash::relay::isControl(buf, n)) {
        const auto type = static_cast<remoteflash::relay::Type>(buf[4]);
        if (type == remoteflash::relay::Type::LookupReply) {
            LookupAnswer answer;
            if (decodeLookup(buf, n, answer))
                handleUdpLookupReply(answer);
        } else if (type == remoteflash::relay::Type::PeerInfo && !client.forceRelay_ && client.idMode_) {
            remoteflash::relay::PeerInfoView peer;
            if (!remoteflash::relay::readPeerInfo(buf, n, peer))
                return true;
            const Endpoint ep = endpointFromWire(peer.ipNbo, peer.portNbo);
            Candidate* direct = nullptr;
            for (auto& cand : cands)
                if (cand->kind == Xport::Udp && cand->direct && !cand->drop)
                    direct = cand.get();
            if (!direct) {
                direct = makeCandidate(Xport::Udp).get();
                direct->direct = true;
            }
            if (direct->udp != ep) {
                direct->udp = ep;
                direct->createdAtUs = nowUs();
                remoteflash::log::info("client: hole punching towards %s\n", ep.toString().c_str());
            }
        }
        return true;
    }
    return false;
}

void StreamClient::NetSession::handleMasterTcpRecord(const uint8_t* rec, size_t n) {
    LookupAnswer answer;
    if (!decodeLookup(rec, n, answer))
        return;
    startTcpCandidate(answer.token, answer.mac, answer.forwarder);
}

std::optional<TcpProxy> StreamClient::NetSession::resolveRelayProxy(const std::string& destination) {
    if (!client.relayProxyResolver_)
        return client.relayProxy_;
    char host[256]{};
    int port = 0;
    const auto route = client.relayProxyResolver_(destination.c_str(), host, sizeof(host), &port);
    if (route == 0)
        return TcpProxy{};
    if ((route == 1 || route == 2) && port > 0 && port <= 65535 && host[0] && !host[255])
        return TcpProxy{host, static_cast<uint16_t>(port), route == 2};
    remoteflash::log::warn("client: cannot resolve proxy for %s\n", destination.c_str());
    return std::nullopt;
}

void StreamClient::NetSession::startTcpCandidate(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd) {
    if (tcpCandidateLive())
        return;  // one TCP standby is enough to compare against UDP
    const auto proxy = resolveRelayProxy(fwd.toString());
    if (!proxy)
        return;
    auto sp = makeCandidate(Xport::Tcp);
    Candidate* raw = sp.get();
    std::memcpy(raw->bindToken, token, remoteflash::relay::kTokenSize);
    raw->hasToken = true;
    raw->hasBindMac = mac != nullptr;
    if (raw->hasBindMac)
        std::memcpy(raw->bindMac, mac, remoteflash::relay::kRelayTokenMacSize);
    raw->udp = fwd;
    auto tcp = std::make_shared<TcpConn>();
    raw->tcp = tcp;
    std::weak_ptr<Candidate> weak(sp);
    const Endpoint dest = fwd;
    const bool ok = tcp->start(
        dest,
        [&, weak, dest] {
            auto s = weak.lock();
            if (!s || s->drop || !s->tcp || !s->hasToken)
                return;
            uint8_t b[64];
            const size_t bn = remoteflash::relay::writeBind(b, s->bindToken, s->hasBindMac ? s->bindMac : nullptr);
            if (s->tcp->sendRecord({b, bn}, /*priority=*/true) == TcpConn::SendResult::Accepted) {
                s->tcpBound = true;  // Bind must be the stream's first record
                remoteflash::log::info("client: bound tcp candidate %llu to forwarder %s\n",
                                       static_cast<unsigned long long>(s->id), dest.toString().c_str());
            }
        },
        [&, weak](const uint8_t* rec, size_t rn) {
            auto s = weak.lock();
            if (!s)
                return;
            std::vector<uint8_t> copy(rec, rec + rn);
            runOnLoop([&, s, copy] {
                if (!s->drop)
                    handleSessionRecord(*s, copy.data(), copy.size());
            });
        },
        [&, weak] {
            auto s = weak.lock();
            if (!s)
                return;
            runOnLoop([&, s] {
                if (s->drop)
                    return;  // closed by us as part of the teardown
                remoteflash::log::info("client: tcp candidate %llu closed by the peer\n",
                                       static_cast<unsigned long long>(s->id));
                // An active TCP path that dies must not linger as a live
                // candidate: it would block the next TCP lookup for its TTL.
                killCandidate(*s);
            });
        },
        TcpConn::kDefaultConnectTimeoutMs, *proxy);
    if (!ok) {
        remoteflash::log::warn("client: cannot start tcp connection to %s\n", fwd.toString().c_str());
        killCandidate(*raw);
    }
}

void StreamClient::NetSession::startTcpLookup() {
    if (!masterTcp.port)
        return;
    const auto authority = (masterHost.find(':') == std::string::npos ? masterHost : "[" + masterHost + "]") + ":" +
                           std::to_string(masterTcp.port);
    const auto proxy = resolveRelayProxy(authority);
    if (!proxy)
        return;
    auto destination = masterTcp;
    if (client.relayProxyResolver_ && !*proxy) {
        const auto direct = Endpoint::resolve(masterHost, masterTcp.port);
        if (!direct) {
            remoteflash::log::warn("client: cannot resolve master %s\n", authority.c_str());
            return;
        }
        destination = *direct;
    }
    auto job = std::make_shared<MasterJob>();
    job->startedUs = nowUs();
    job->conn = std::make_shared<TcpConn>();
    masterJobs.push_back(job);
    std::weak_ptr<MasterJob> jobWeak(job);
    std::weak_ptr<TcpConn> connWeak(job->conn);
    const std::string id = client.deviceId_;
    const std::string relayKey = client.relayKey_;
    const std::vector<uint8_t> accountTicket = client.accountTicketSnapshot();
    const bool ok = job->conn->start(
        destination,
        [connWeak, id, relayKey, accountTicket] {
            auto conn = connWeak.lock();
            if (!conn || !conn->connected())
                return;
            uint8_t rec[256];
            size_t n = remoteflash::relay::writeLookupId(rec, id.c_str());
            if (!accountTicket.empty())
                n = remoteflash::relay::appendAccountAuth(rec, n, accountTicket.data(), accountTicket.size());
            else if (!relayKey.empty())
                n = remoteflash::relay::appendAccessKeyAuth(rec, n, relayKey);
            conn->sendRecord({rec, n});
        },
        [&, jobWeak, connWeak](const uint8_t* rec, size_t n) {
            std::vector<uint8_t> copy(rec, rec + n);
            runOnLoop([&, jobWeak, connWeak, copy] {
                auto job = jobWeak.lock();
                auto conn = connWeak.lock();
                if (!job || !conn || job->conn != conn)
                    return;
                std::erase(masterJobs, job);
                conn->close();
                handleMasterTcpRecord(copy.data(), copy.size());
            });
        },
        [&, jobWeak, connWeak] {
            runOnLoop([&, jobWeak, connWeak] {
                auto job = jobWeak.lock();
                auto conn = connWeak.lock();
                if (!job || !conn || job->conn != conn)
                    return;
                std::erase(masterJobs, job);
                conn->close();
            });
        },
        TcpConn::kDefaultConnectTimeoutMs, *proxy, masterHost);
    if (!ok) {
        std::erase(masterJobs, job);
        remoteflash::log::warn("client: cannot dial master over tcp\n");
    } else {
        remoteflash::log::info("client: looking up device id over tcp\n");
    }
}

}  // namespace remoteflash
