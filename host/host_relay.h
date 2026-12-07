#pragma once

// Master registration, forwarder pairing/binding and hole punching for a host
// session. This is the only part of the session that talks to the relay
// infrastructure: it owns its timers and connections and reaches the session
// through the narrow RelayHost interface, so the session state machine does
// not carry relay bookkeeping and the relay logic does not walk paths.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "host_network.h"
#include "remoteflash/endpoint.h"
#include "remoteflash/nat_probe.h"
#include "remoteflash/uv_socket.h"
#include "remoteflash/uv_tcp.h"

class Passwords;

// What relay registration needs from the session host, and nothing more.
class RelayHost {
public:
    virtual ~RelayHost() = default;

    // The relay layer has accepted a pairing offer for `forwarder`. The
    // session decides what follows: a UDP forwarder needs no path until the
    // client's traffic arrives, while TCP has to dial a candidate.
    virtual void forwarderPaired(const uint8_t* token, const uint8_t* mac, const Endpoint& forwarder, bool tcp) = 0;

    // A live path still uses this forwarder, so its relay slot must stay warm.
    virtual bool udpPathAlive(const Endpoint& forwarder) = 0;
    virtual bool udpForwarderBusy(const Endpoint& forwarder) = 0;
    virtual bool sessionActive() = 0;
    virtual bool shuttingDown() const = 0;
};

// Everything that runs between the session socket and the relay
// infrastructure: NAT behavior probe, master registration over UDP and TCP,
// pair offers from the forwarder, hole punching and the forwarder bind
// keepalive. All state is loop-thread only.
class RelayLink {
public:
    RelayLink(UvSocket& sock, RelayHost& host, const HostIdentity& identity, std::string deviceId,
              std::optional<Endpoint> relayEp, bool forceRelay, std::string relayKey, std::vector<uint8_t> accountCert,
              Passwords& passwords);

    // NAT behavior probe against the master; a no-op without a relay or when
    // --force-relay makes punching pointless.
    void start(uint64_t nowUs);

    // Housekeeping pass: probe rounds, master TCP, registration, punch, bind.
    void pump(uint64_t now);

    // Inbound classification for the session socket. consumeProbe/consumeControl
    // return true when the datagram belonged to the relay layer.
    bool consumeProbe(const Endpoint& from, const uint8_t* data, size_t n);
    bool consumeControl(const Endpoint& from, const uint8_t* data, size_t n);

    // --force-relay: everything that is not the paired forwarder is dropped.
    bool blockedSource(const Endpoint& from) const;

    // Loop-thread teardown of the master connection.
    void shutdown();

private:
    void acceptPairOffer(const uint8_t* token, const uint8_t* mac, const Endpoint& fwd, bool tcp);
    void handleControl(const uint8_t* data, size_t n);
    void handleMasterRecord(const uint8_t* rec, size_t n);
    void ensureMasterTcp();
    void sendBind();
    void sendPunch();
    void sendRegistration();
    size_t writeRegistration(std::span<uint8_t> out);
    void handleRegisterAck(remoteflash::relay::Status status);

    UvSocket& sock;
    RelayHost& host;
    const HostIdentity& identity;
    const std::string deviceId;
    const std::optional<Endpoint> relayEp;
    const bool forceRelay;
    const std::string relayKey;              // deployment access key (empty: none)
    const std::vector<uint8_t> accountCert;  // account-signed device certificate (empty: none)
    Passwords& passwords;

    NatProbe natProbe;
    bool natTypeLogged = false;

    struct PunchTarget {
        Endpoint ep;
        uint64_t untilUs = 0;
        uint64_t lastPunchUs = 0;
    };

    std::optional<Endpoint> forwarderEp;
    std::vector<Endpoint> allowedForwarders;
    uint8_t pairToken[remoteflash::relay::kTokenSize] = {};
    uint8_t pairMac[remoteflash::relay::kRelayTokenMacSize] = {};
    bool hasPairMac = false;
    uint64_t pairOfferUs = 0;
    uint64_t lastBindUs = 0;
    uint64_t lastRegisterUs = 0;
    std::optional<remoteflash::relay::Status> lastRegisterStatus;
    uint64_t lastDailyCheckUs = 0;
    std::vector<PunchTarget> punches;

    std::shared_ptr<TcpConn> masterTcp;
    bool masterReady = false;
    uint64_t lastTcpRegisterUs = 0;
    uint64_t masterRetryUs = 0;
};
