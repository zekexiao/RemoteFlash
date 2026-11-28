#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Control protocol between TypeFast endpoints and the untrusted relay server.
// All integers little-endian. Every relay control datagram starts with the
// 4-byte magic 'TFR1'; anything else arriving at the relay is opaque TypeFast
// traffic to be forwarded verbatim between the paired endpoints.
//
// Each host owns a persistent 9-digit device id (generated once locally,
// regenerated only on collision). Flow:
//   host   -> relay: Register{id}      (every 10 s, keeps NAT mapping alive)
//   relay  -> host:   RegisterAck{status}   (status collision -> host picks a new id)
//   client -> relay: Lookup{id}
//   relay  -> client: LookupReply{status}
//   If found, the relay pairs host endpoint <-> client endpoint and forwards
//   all non-control datagrams between them in both directions. The PIN never
//   reaches the relay: it only keying material for the end-to-end handshake.
namespace tf::relay {

inline constexpr uint16_t kDefaultPort = 47810;
inline constexpr uint8_t kMagic[4] = {'T', 'F', 'R', '1'};
inline constexpr size_t kIdSize = 9;  // ASCII digits

enum class Type : uint8_t {
    Register = 1,
    RegisterAck = 2,
    LookupId = 3,
    LookupReply = 4,
    LookupPin = 5,
    PeerInfo = 6,
    Punch = 7,
};

enum class Status : uint8_t {
    Ok = 0,
    NotFound = 1,
    IdCollision = 2,
};

inline constexpr size_t kPinSize = 6;  // ASCII digits; rendezvous handle for IP-mode fallback only
inline constexpr size_t kHeaderSize = 5;  // magic + type
inline constexpr size_t kRegisterSize = kHeaderSize + kIdSize + kPinSize;
inline constexpr size_t kRegisterAckSize = kHeaderSize + 1;
inline constexpr size_t kLookupIdSize = kHeaderSize + kIdSize;
inline constexpr size_t kLookupPinSize = kHeaderSize + kPinSize;
inline constexpr size_t kLookupReplySize = kHeaderSize + 1;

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

// IPv4 endpoint as observed by the relay: 4 address bytes (network order) +
// 2 port bytes (network order). Sent to both sides of a fresh pairing so they
// can attempt UDP hole punching; traffic falls back to relay forwarding when
// the direct path never materializes (e.g. symmetric NAT).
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

}  // namespace tf::relay
