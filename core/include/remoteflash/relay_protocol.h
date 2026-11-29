#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Control protocol between remoteflash endpoints and the rendezvous/forwarding
// infrastructure. All integers little-endian except endpoint bytes, which are
// network order. Every control datagram starts with the 4-byte magic 'RFR1';
// anything else arriving at a forwarder is opaque remoteflash traffic to be
// forwarded verbatim between the token-bound endpoints.
//
// The infrastructure splits into two independent programs:
//   remoteflash_master     - discovery only: host registrations, forwarder liveness,
//                   pairing coordination. Sees a few tiny UDP packets, no video.
//   remoteflash_forwarder  - pure data plane: learns pairings from Bind datagrams and
//                   forwards opaque traffic. Completely stateless about who is
//                   paired with whom beyond the tokens it sees.
//
// Flow:
//   forwarder -> master: ForwarderHello{port, advertiseIp}  (every 5 s)
//   host      -> master: Register{id}                      (every 10 s)
//   master    -> host:   RegisterAck{status}
//   client    -> master: LookupId
//   master    -> client: LookupReply{status, token, forwarder endpoint}
//   master    -> host:   PairOffer{token, forwarder endpoint}   (unsolicited push;
//                        the registration heartbeats keep the NAT mapping open)
//   master    -> both:   PeerInfo{peer public endpoint} for UDP hole punching
//   both      -> forwarder: Bind{token}  (first traffic; the forwarder pairs the
//                        first two endpoints that present the same token)
//
// The token is a fresh 128-bit random value per pairing; presenting it is what
// authorizes an endpoint into the pairing, so the forwarder needs no control
// channel of its own. Passwords never reach either server: they are only
// keying material for the end-to-end handshake, and rendezvous happens by
// device id alone.
namespace remoteflash::relay {

inline constexpr uint16_t kDefaultPort = 47810;           // remoteflash_master
inline constexpr uint16_t kDefaultForwarderPort = 47811;  // remoteflash_forwarder
// The master's NAT-probe socket sits at master-port + 2. +1 is the forwarder
// default port, which coexists with the master in same-machine deployments.
inline constexpr uint16_t kNatProbePortOffset = 2;
inline constexpr uint8_t kMagic[4] = {'T', 'F', 'R', '1'};
inline constexpr size_t kIdSize = 9;   // ASCII digits
inline constexpr size_t kTokenSize = 16;  // random bytes, pairing credential

enum class Type : uint8_t {
    Register = 1,
    RegisterAck = 2,
    LookupId = 3,
    LookupReply = 4,
    PeerInfo = 6,
    Punch = 7,
    ForwarderHello = 8,
    PairOffer = 9,
    Bind = 10,
    NatProbe = 11,
    NatReply = 12,
};

enum class Status : uint8_t {
    Ok = 0,
    NotFound = 1,
    IdCollision = 2,
    NoForwarder = 3,  // host exists but no live forwarder can carry the traffic
};

inline constexpr size_t kHeaderSize = 5;  // magic + type
inline constexpr size_t kIdentityKeySize = 32;  // ed25519 public key of a registered host
inline constexpr size_t kRegisterSize = kHeaderSize + kIdSize;
// Register v2 appends the host long-term identity key. The master accepts
// both forms; v1 registrations simply pair without a verifiable identity.
inline constexpr size_t kRegisterV2Size = kRegisterSize + kIdentityKeySize;
inline constexpr size_t kRegisterAckSize = kHeaderSize + 1;
inline constexpr size_t kLookupIdSize = kHeaderSize + kIdSize;
inline constexpr size_t kLookupReplySize = kHeaderSize + 1;  // failure form
// Successful lookup: status plus the pairing token and the forwarder endpoint
// (IPv4 address + port, both network order).
inline constexpr size_t kLookupReplyOkSize = kHeaderSize + 1 + kTokenSize + 6;
// v2 appends the host identity key the master knows from registration, so the
// client can verify the handshake signature and nobody along the relay path
// (master, forwarder, network attacker) can MITM the plaintext key exchange
// without the host key itself having been swapped at registration time.
inline constexpr size_t kLookupReplyOkV2Size = kLookupReplyOkSize + kIdentityKeySize;
// Authenticated registration: port + advertise-ip + unix timestamp (8 LE) +
// HMAC-SHA256 over everything after the type byte, keyed with the shared
// forwarder secret. Masters configured without a secret accept any hello.
inline constexpr size_t kForwarderHelloSize = kHeaderSize + 2 + 4 + 8 + 32;
inline constexpr size_t kPairOfferSize = kHeaderSize + kTokenSize + 6;
inline constexpr size_t kBindSize = kHeaderSize + kTokenSize;

inline bool isControl(const uint8_t* data, size_t size) {
    return size >= 4 && std::memcmp(data, kMagic, 4) == 0;
}

inline bool validId(const char* id) {
    for (size_t i = 0; i < kIdSize; ++i)
        if (id[i] < '0' || id[i] > '9')
            return false;
    return true;
}

inline size_t writeRegister(uint8_t* out, const char id[kIdSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Register);
    std::memcpy(out + 5, id, kIdSize);
    return kRegisterSize;
}

inline size_t writeRegisterV2(uint8_t* out, const char id[kIdSize], const uint8_t hostKey[kIdentityKeySize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Register);
    std::memcpy(out + 5, id, kIdSize);
    std::memcpy(out + 5 + kIdSize, hostKey, kIdentityKeySize);
    return kRegisterV2Size;
}

inline size_t writeLookupId(uint8_t* out, const char id[kIdSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupId);
    std::memcpy(out + 5, id, kIdSize);
    return kLookupIdSize;
}

inline size_t writeRegisterAck(uint8_t* out, Status status) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::RegisterAck);
    out[5] = static_cast<uint8_t>(status);
    return kRegisterAckSize;
}

// IPv4 endpoint as observed by the master: 4 address bytes (network order) +
// 2 port bytes (network order). Sent to both sides of a fresh pairing so they
// can attempt UDP hole punching; traffic falls back to the forwarder when the
// direct path never materializes (e.g. symmetric NAT).
inline constexpr size_t kPeerInfoSize = kHeaderSize + 6;
inline constexpr size_t kPunchSize = kHeaderSize;

inline size_t writePeerInfo(uint8_t* out, const uint8_t ipNbo[4], const uint8_t portNbo[2]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::PeerInfo);
    std::memcpy(out + 5, ipNbo, 4);
    std::memcpy(out + 9, portNbo, 2);
    return kPeerInfoSize;
}

inline size_t writePunch(uint8_t* out) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Punch);
    return kPunchSize;
}

inline size_t writeLookupReply(uint8_t* out, Status status) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupReply);
    out[5] = static_cast<uint8_t>(status);
    return kLookupReplySize;
}

inline size_t writeLookupReplyOk(uint8_t* out, const uint8_t token[kTokenSize], const uint8_t fwdIpNbo[4],
                                 const uint8_t fwdPortNbo[2]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupReply);
    out[5] = static_cast<uint8_t>(Status::Ok);
    std::memcpy(out + 6, token, kTokenSize);
    std::memcpy(out + 6 + kTokenSize, fwdIpNbo, 4);
    std::memcpy(out + 6 + kTokenSize + 4, fwdPortNbo, 2);
    return kLookupReplyOkSize;
}

inline size_t writeLookupReplyOkV2(uint8_t* out, const uint8_t token[kTokenSize], const uint8_t fwdIpNbo[4],
                                   const uint8_t fwdPortNbo[2], const uint8_t hostKey[kIdentityKeySize]) {
    const size_t n = writeLookupReplyOk(out, token, fwdIpNbo, fwdPortNbo);
    std::memcpy(out + n, hostKey, kIdentityKeySize);
    return n + kIdentityKeySize;
}

inline size_t writePairOffer(uint8_t* out, const uint8_t token[kTokenSize], const uint8_t fwdIpNbo[4],
                             const uint8_t fwdPortNbo[2]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::PairOffer);
    std::memcpy(out + 5, token, kTokenSize);
    std::memcpy(out + 5 + kTokenSize, fwdIpNbo, 4);
    std::memcpy(out + 5 + kTokenSize + 4, fwdPortNbo, 2);
    return kPairOfferSize;
}

inline size_t writeBind(uint8_t* out, const uint8_t token[kTokenSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Bind);
    std::memcpy(out + 5, token, kTokenSize);
    return kBindSize;
}

// listenPortNbo: the forwarder's data-plane port. advertiseIpNbo: all-zero to
// mean "use the source address of this datagram", otherwise an explicit public
// IPv4 for deployments behind 1:1 NAT. The caller fills the trailing timestamp
// (8 bytes LE unix seconds at kForwarderHelloTsOffset) and HMAC-SHA256 keyed
// with the shared secret (32 bytes at kForwarderHelloHmacOffset); with no
// secret configured the trailing bytes stay zeroed.
inline constexpr size_t kForwarderHelloTsOffset = kHeaderSize + 6;
inline constexpr size_t kForwarderHelloHmacOffset = kForwarderHelloTsOffset + 8;

inline size_t writeForwarderHello(uint8_t* out, const uint8_t listenPortNbo[2], const uint8_t advertiseIpNbo[4]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::ForwarderHello);
    std::memcpy(out + 5, listenPortNbo, 2);
    std::memcpy(out + 7, advertiseIpNbo, 4);
    std::memset(out + kForwarderHelloTsOffset, 0, 8 + 32);
    return kForwarderHelloSize;
}

// NAT behavior probing (STUN-lite). The master listens on a second UDP socket
// at port+1 purely for this. A probe carries a random 4-byte cookie; the reply
// echoes it plus the source endpoint the master observed (network order).
// - Probe sent to the main port is answered from the main port, and a copy is
//   also sent from the secondary socket: receiving that copy proves the NAT
//   passes unsolicited inbound traffic (endpoint-independent filtering).
// - Probing both ports from one local socket and comparing the observed
//   endpoints detects endpoint-dependent mapping (symmetric NAT), where hole
//   punching cannot work.
inline constexpr size_t kNatProbeSize = kHeaderSize + 4;
inline constexpr size_t kNatReplySize = kHeaderSize + 4 + 6;

inline size_t writeNatProbe(uint8_t* out, const uint8_t cookie[4]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::NatProbe);
    std::memcpy(out + 5, cookie, 4);
    return kNatProbeSize;
}

inline size_t writeNatReply(uint8_t* out, const uint8_t cookie[4], const uint8_t ipNbo[4], const uint8_t portNbo[2]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::NatReply);
    std::memcpy(out + 5, cookie, 4);
    std::memcpy(out + 9, ipNbo, 4);
    std::memcpy(out + 13, portNbo, 2);
    return kNatReplySize;
}

}  // namespace remoteflash::relay
