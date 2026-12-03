#pragma once

// Host-side transport candidates. A path is the unit the relay, NAT rebinding
// and path-switch logic move around: one remote endpoint plus the secure
// channel state it has authenticated. The type is independent of the session
// state machine, so every host network module can create and inspect
// candidates without pulling in the whole class definition.

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "remoteflash/crypto.h"
#include "remoteflash/net_path.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"

// One transport-level candidate. The host may hold a UDP candidate and a TCP
// candidate at the same time; exactly one of them can claim the session slot.
// Transport, keys and counters come from PathLink, which the client's
// candidates use as well.
struct HostPath : remoteflash::PathLink {
    using Kind = remoteflash::PathKind;

    uint32_t peerIp = 0;

    remoteflash::KeyPair handshakeKeys;
    remoteflash::CryptoKey clientPublic{};
    struct AltKey {
        remoteflash::SessionKeys keys;
        bool isTemp = false;
    };
    std::vector<AltKey> altKeys;
    bool haveKeys = false;
    bool handshakeEstablished = false;
    bool sessionUsedTemp = false;
    int trialsLeft = 0;
    uint64_t handshakeStartedUs = 0;
    uint64_t lastPrincipalSwapUs = 0;
    uint64_t lastSwapLogUs = 0;

    uint8_t bindToken[remoteflash::relay::kTokenSize] = {};
    uint8_t bindMac[remoteflash::relay::kRelayTokenMacSize] = {};
    bool hasBindMac = false;

    remoteflash::Hello hello;
    uint64_t lastHelloUs = 0;
    std::optional<remoteflash::AllowUpdateMsg> stagedAllow;

    bool active = false;
    bool drop = false;
};
