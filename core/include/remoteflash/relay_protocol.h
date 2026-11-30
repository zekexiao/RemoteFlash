#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Control protocol v3 between remoteflash endpoints and the rendezvous/
// forwarding infrastructure. All integers little-endian except endpoint bytes,
// which are network order. Every control message starts with the 4-byte magic
// 'TFR3'; anything else is not ours. Deployment is v3-only: unknown magics are
// dropped, there is no TFR1/TFR2 fallback.
//
// The infrastructure splits into two independent programs:
//   remoteflash_master     - discovery only: host registrations, forwarder liveness,
//                   pairing coordination. Sees tiny control traffic, no video.
//   remoteflash_forwarder  - pure data plane: learns pairings from Bind messages and
//                   forwards opaque session records. Stateless about who is paired
//                   beyond the tokens it sees.
//
// Each program listens on UDP AND TCP at its default port (master 47810,
// forwarder 47811). The same message layouts ride both transports; the
// transport the message arrived on selects the registry the master consults,
// so a TCP query only ever pairs with TCP-registered hosts and TCP forwarders.
// TCP messages are record-framed (u16 length prefix, see record_framing.h)
// because TCP is a byte stream; UDP datagrams are one record each.
//
// Flow (UDP and TCP are structurally identical; TCP replaces the hole-punch
// machinery with the connection itself):
//   forwarder -> master: ForwarderHello{port, advertiseIp, ts, hmac} (every 5 s)
//   host      -> master: Register{id, identityKey}                  (every 10 s)
//   master    -> host:   RegisterAck{status}      (TCP: on the same connection)
//   client    -> master: LookupId{id}
//   master    -> client: LookupReply{status, token, forwarder, identityKey}
//   master    -> host:   PairOffer{token, forwarder} (UDP: pushed to the
//                        registration endpoint; TCP: on the registration connection)
//   master    -> both:   PeerInfo{peer public endpoint}  (UDP only, hole punch)
//   both      -> forwarder: Bind{token}  (UDP datagram / first TCP record)
//
// The token is a fresh 128-bit random value per lookup; presenting it is what
// authorizes an endpoint into the pairing. Passwords never reach either
// server: they are only keying material for the end-to-end handshake, and
// rendezvous happens by device id alone. In v3 the host identity key is
// mandatory in Register and in a successful LookupReply: an unverifiable
// rendezvous no longer exists.
namespace remoteflash::relay {

inline constexpr uint16_t kDefaultPort = 47810;           // remoteflash_master (UDP and TCP)
inline constexpr uint16_t kDefaultForwarderPort = 47811;  // remoteflash_forwarder (UDP and TCP)
// The master's NAT-probe UDP socket sits at master-port + 2. +1 is the
// forwarder default port, which coexists with the master in same-machine
// deployments. The probe is UDP-only by nature and keeps that offset in v3.
inline constexpr uint16_t kNatProbePortOffset = 2;
inline constexpr uint8_t kMagic[4] = {'T', 'F', 'R', '3'};
inline constexpr size_t kIdSize = 9;      // ASCII digits
inline constexpr size_t kTokenSize = 16;  // random bytes, pairing credential
inline constexpr size_t kIdentityKeySize = 32;  // ed25519 public key of a registered host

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
    NoForwarder = 3,  // host exists but no live forwarder on this transport
};

inline constexpr size_t kHeaderSize = 5;  // magic + type
// Register is fixed-size in v3: the identity key is mandatory.
inline constexpr size_t kRegisterSize = kHeaderSize + kIdSize + kIdentityKeySize;
inline constexpr size_t kRegisterAckSize = kHeaderSize + 1;
inline constexpr size_t kLookupIdSize = kHeaderSize + kIdSize;
inline constexpr size_t kLookupReplySize = kHeaderSize + 1;  // failure form
// Successful lookup: status + token + forwarder endpoint (IPv4 address + port,
// network order) + the host identity key. Fixed size; the key is mandatory.
inline constexpr size_t kLookupReplyOkSize = kHeaderSize + 1 + kTokenSize + 6 + kIdentityKeySize;
inline constexpr size_t kPairOfferSize = kHeaderSize + kTokenSize + 6;
inline constexpr size_t kBindSize = kHeaderSize + kTokenSize;
inline constexpr size_t kPeerInfoSize = kHeaderSize + 6;
inline constexpr size_t kPunchSize = kHeaderSize;
// Authenticated registration: port + advertise-ip + unix timestamp (8 LE) +
// HMAC-SHA256 over everything after the type byte, keyed with the shared
// forwarder secret. Masters configured without a secret accept any hello.
inline constexpr size_t kForwarderHelloSize = kHeaderSize + 2 + 4 + 8 + 32;

inline bool isControl(const uint8_t* data, size_t size) {
    return size >= 4 && std::memcmp(data, kMagic, 4) == 0;
}

inline bool validId(const char* id) {
    for (size_t i = 0; i < kIdSize; ++i)
        if (id[i] < '0' || id[i] > '9')
            return false;
    return true;
}

inline size_t writeRegister(uint8_t* out, const char id[kIdSize], const uint8_t hostKey[kIdentityKeySize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Register);
    std::memcpy(out + 5, id, kIdSize);
    std::memcpy(out + 5 + kIdSize, hostKey, kIdentityKeySize);
    return kRegisterSize;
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
// 2 port bytes (network order). UDP only: sent to both sides of a fresh
// pairing so they can attempt hole punching; TCP sessions never need it.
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
                                 const uint8_t fwdPortNbo[2], const uint8_t hostKey[kIdentityKeySize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupReply);
    out[5] = static_cast<uint8_t>(Status::Ok);
    std::memcpy(out + 6, token, kTokenSize);
    std::memcpy(out + 6 + kTokenSize, fwdIpNbo, 4);
    std::memcpy(out + 6 + kTokenSize + 4, fwdPortNbo, 2);
    std::memcpy(out + 6 + kTokenSize + 6, hostKey, kIdentityKeySize);
    return kLookupReplyOkSize;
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
// mean "use the source of this message", otherwise an explicit public IPv4
// for deployments behind 1:1 NAT. The caller fills the trailing timestamp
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

// NAT behavior probing (STUN-lite, UDP only). The master listens on a second
// UDP socket at port+2 purely for this. A probe carries a random 4-byte
// cookie; the reply echoes it plus the source endpoint the master observed
// (network order).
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
