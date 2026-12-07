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

    // The client's Hello key and the KeyReply ciphertext encapsulating to it.
    // Both are kept so a retransmitted Hello gets the same reply: the client
    // must be able to recover the secret it already started using.
    remoteflash::HandshakePublicKey clientPublic{};
    remoteflash::HandshakeCiphertext ciphertext{};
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
    // Slices of the handshake messages, the only ones that span two datagrams.
    // Steady-state traffic never touches this.
    remoteflash::HandshakeAssembly helloAsm;
    uint64_t lastHelloUs = 0;
    std::optional<remoteflash::AllowUpdateMsg> stagedAllow;

    // Nonzero while this path is the active transport for a HostSession.
    uint64_t sessionId = 0;
    bool isActive() const { return sessionId != 0; }
    bool drop = false;
};
