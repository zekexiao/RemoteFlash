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
//   host      -> master: Register{id, pin}                  (every 10 s)
//   master    -> host:   RegisterAck{status}
//   client    -> master: LookupId / LookupPin
//   master    -> client: LookupReply{status, token, forwarder endpoint}
//   master    -> host:   PairOffer{token, forwarder endpoint}   (unsolicited push;
//                        the registration heartbeats keep the NAT mapping open)
//   master    -> both:   PeerInfo{peer public endpoint} for UDP hole punching
//   both      -> forwarder: Bind{token}  (first traffic; the forwarder pairs the
//                        first two endpoints that present the same token)
//
// The token is a fresh 128-bit random value per pairing; presenting it is what
// authorizes an endpoint into the pairing, so the forwarder needs no control
// channel of its own. The PIN never reaches either server: it is only keying
// material for the end-to-end handshake.
namespace remoteflash::relay {

inline constexpr uint16_t kDefaultPort = 47810;           // remoteflash_master
inline constexpr uint16_t kDefaultForwarderPort = 47811;  // remoteflash_forwarder
inline constexpr uint8_t kMagic[4] = {'T', 'F', 'R', '1'};
inline constexpr size_t kIdSize = 9;   // ASCII digits
inline constexpr size_t kTokenSize = 16;  // random bytes, pairing credential

enum class Type : uint8_t {
    Register = 1,
    RegisterAck = 2,
    LookupId = 3,
    LookupReply = 4,
    LookupPin = 5,
    PeerInfo = 6,
    Punch = 7,
    ForwarderHello = 8,
    PairOffer = 9,
    Bind = 10,
};

enum class Status : uint8_t {
    Ok = 0,
    NotFound = 1,
    IdCollision = 2,
    NoForwarder = 3,  // host exists but no live forwarder can carry the traffic
};

inline constexpr size_t kPinSize = 6;  // lowercase alphanumeric; rendezvous handle for IP-mode fallback only
inline constexpr size_t kHeaderSize = 5;  // magic + type
inline constexpr size_t kRegisterSize = kHeaderSize + kIdSize + kPinSize;
inline constexpr size_t kRegisterAckSize = kHeaderSize + 1;
inline constexpr size_t kLookupIdSize = kHeaderSize + kIdSize;
inline constexpr size_t kLookupPinSize = kHeaderSize + kPinSize;
inline constexpr size_t kLookupReplySize = kHeaderSize + 1;  // failure form
// Successful lookup: status plus the pairing token and the forwarder endpoint
// (IPv4 address + port, both network order).
inline constexpr size_t kLookupReplyOkSize = kHeaderSize + 1 + kTokenSize + 6;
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

inline size_t writeRegister(uint8_t* out, const char id[kIdSize], const char pin[kPinSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Register);
    std::memcpy(out + 5, id, kIdSize);
    std::memcpy(out + 5 + kIdSize, pin, kPinSize);
    return kRegisterSize;
}

inline size_t writeLookupId(uint8_t* out, const char id[kIdSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupId);
    std::memcpy(out + 5, id, kIdSize);
    return kLookupIdSize;
}

inline size_t writeLookupPin(uint8_t* out, const char pin[kPinSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupPin);
    std::memcpy(out + 5, pin, kPinSize);
    return kLookupPinSize;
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

}  // namespace remoteflash::relay
