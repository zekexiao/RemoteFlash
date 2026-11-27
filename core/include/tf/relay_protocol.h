#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Control protocol between TypeFast endpoints and the untrusted relay server.
// All integers little-endian. Every relay control datagram starts with the
// 4-byte magic 'TFR1'; anything else arriving at the relay is opaque TypeFast
// traffic to be forwarded verbatim between the paired endpoints.
//
// Flow:
//   host   -> relay: Register{pin}     (every 10 s, keeps NAT mapping alive)
//   relay  -> host:   RegisterAck
//   client -> relay: Lookup{pin}
//   relay  -> client: LookupReply{status}
//   If found, the relay pairs host endpoint <-> client endpoint and forwards
//   all non-control datagrams between them in both directions. The end-to-end
//   TypeFast handshake/encryption is untouched; the relay never sees keys.
namespace tf::relay {

inline constexpr uint16_t kDefaultPort = 47810;
inline constexpr uint8_t kMagic[4] = {'T', 'F', 'R', '1'};
inline constexpr size_t kPinSize = 6;  // ASCII digits

enum class Type : uint8_t {
    Register = 1,
    RegisterAck = 2,
    Lookup = 3,
    LookupReply = 4,
};

enum class Status : uint8_t {
    Ok = 0,
    NotFound = 1,
};

inline constexpr size_t kHeaderSize = 5;  // magic + type
inline constexpr size_t kRegisterSize = kHeaderSize + kPinSize;
inline constexpr size_t kLookupSize = kHeaderSize + kPinSize;
inline constexpr size_t kLookupReplySize = kHeaderSize + 1;

inline bool isControl(const uint8_t* data, size_t size) {
    return size >= 4 && std::memcmp(data, kMagic, 4) == 0;
}

inline size_t writeRegister(uint8_t* out, const char pin[kPinSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Register);
    std::memcpy(out + 5, pin, kPinSize);
    return kRegisterSize;
}

inline size_t writeLookup(uint8_t* out, const char pin[kPinSize]) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::Lookup);
    std::memcpy(out + 5, pin, kPinSize);
    return kLookupSize;
}

inline size_t writeRegisterAck(uint8_t* out) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::RegisterAck);
    return kHeaderSize;
}

inline size_t writeLookupReply(uint8_t* out, Status status) {
    std::memcpy(out, kMagic, 4);
    out[4] = static_cast<uint8_t>(Type::LookupReply);
    out[5] = static_cast<uint8_t>(status);
    return kLookupReplySize;
}

}  // namespace tf::relay
