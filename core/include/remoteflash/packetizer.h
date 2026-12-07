#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>

#include "remoteflash/protocol.h"

namespace remoteflash {

struct FrameInfo {
    uint32_t frameId = 0;
    FrameType type = FrameType::Delta;
    Codec codec = Codec::Hevc;
    uint64_t captureTsUs = 0;
};

// Splits one encoded frame into datagrams and hands each to `send`.
// `seq` is the per-direction packet counter and is advanced per datagram.
// `fecGroupSize` >= 2 adds one XOR parity fragment per group of that many
// data fragments (0 = no FEC). Returns false if the frame is empty or too
// large.
bool packetizeFrame(const FrameInfo& info, std::span<const uint8_t> data, uint16_t session, std::atomic<uint64_t>& seq,
                    const std::function<void(std::span<const uint8_t>)>& send, uint16_t fecGroupSize = 0);

// Serializes one fragment of a frame into `out`, exactly as packetizeFrame
// would have produced it. Returns the datagram size, 0 on bad input.
size_t buildFragment(std::span<uint8_t> out, const FrameInfo& info, uint32_t frameSize, uint16_t fragIndex,
                     uint16_t fragCount, uint16_t session, uint64_t seq, std::span<const uint8_t> frameData);

// Rewrites the little-endian PacketHeader::seq field (bytes 4..11) in place so
// one packetized video/FEC fragment can be encrypted with per-client sequence
// numbers without rebuilding or recomputing parity.
inline bool rewritePacketSeq(std::span<uint8_t> datagram, uint64_t seq) {
    if (datagram.size() < kPacketHeaderSize)
        return false;
    for (size_t i = 0; i < 8; ++i)
        datagram[4 + i] = static_cast<uint8_t>((seq >> (i * 8)) & 0xffu);
    return true;
}

}  // namespace remoteflash
