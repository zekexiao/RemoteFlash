#include "remoteflash/packetizer.h"

#include <algorithm>
#include <array>

namespace remoteflash {

size_t buildFragment(std::span<uint8_t> out, const FrameInfo& info, uint32_t frameSize, uint16_t fragIndex,
                     uint16_t fragCount, uint16_t session, uint64_t seq, std::span<const uint8_t> frameData) {
    if (frameData.size() != frameSize || frameSize == 0 || fragCount == 0 || fragIndex >= fragCount)
        return 0;
    const size_t off = static_cast<size_t>(fragIndex) * kMaxVideoPayload;
    if (off >= frameSize)
        return 0;
    const size_t len = std::min(kMaxVideoPayload, static_cast<size_t>(frameSize) - off);
    if (out.size() < kPacketHeaderSize + kVideoHeaderSize + len)
        return 0;

    VideoHeader vh;
    vh.frameId = info.frameId;
    vh.fragIndex = fragIndex;
    vh.fragCount = fragCount;
    vh.type = info.type;
    vh.codec = info.codec;
    vh.captureTsUs = info.captureTsUs;
    vh.frameSize = frameSize;

    ByteWriter w(out);
    write(w, PacketHeader{Channel::Video, 0, session, seq});
    write(w, vh);
    w.putBytes(frameData.subspan(off, len));
    return w.ok() ? w.size() : 0;
}

namespace {

// Number of data fragments that can join a parity group. The trailing group
// is skipped when it holds a single fragment: one fragment has nothing to XOR
// with and the parity would cost a full datagram for no recovery power.
uint16_t fecParityCount(size_t dataFrags, uint16_t groupSize) {
    if (groupSize < kFecGroupMin || dataFrags < 2)
        return 0;
    uint16_t groups = 0;
    for (size_t start = 0; start < dataFrags; start += groupSize) {
        const size_t n = std::min<size_t>(groupSize, dataFrags - start);
        if (n < 2)
            break;
        ++groups;
    }
    return groups;
}

// XOR of the covered data fragments, zero padded to the longest one.
size_t buildParityFragment(std::span<uint8_t> out, const FrameInfo& info, uint32_t frameSize, uint16_t groupIndex,
                           uint16_t parityCount, uint16_t groupSize, uint16_t session, uint64_t seq,
                           std::span<const uint8_t> frameData) {
    if (frameData.size() != frameSize || frameSize == 0)
        return 0;
    const size_t dataFrags = (frameSize + kMaxVideoPayload - 1) / kMaxVideoPayload;
    const size_t start = static_cast<size_t>(groupIndex) * groupSize;
    if (groupIndex >= parityCount || start >= dataFrags)
        return 0;
    const size_t n = std::min<size_t>(groupSize, dataFrags - start);
    if (n < 2)
        return 0;
    const size_t pxOff = start * kMaxVideoPayload;
    if (pxOff >= frameSize)
        return 0;
    const size_t pxLen = std::min(kMaxVideoPayload, static_cast<size_t>(frameSize) - pxOff);
    if (out.size() < kPacketHeaderSize + kVideoHeaderSize + pxLen)
        return 0;

    VideoHeader vh;
    vh.frameId = info.frameId;
    vh.fragIndex = groupIndex;
    vh.fragCount = parityCount;
    vh.type = info.type;
    vh.codec = info.codec;
    vh.reserved = static_cast<uint16_t>(kVideoFecParity | groupSize);
    vh.captureTsUs = info.captureTsUs;
    vh.frameSize = frameSize;

    ByteWriter w(out);
    write(w, PacketHeader{Channel::Video, 0, session, seq});
    write(w, vh);
    std::array<uint8_t, kMaxVideoPayload> parity{};
    for (size_t i = start; i < start + n; ++i) {
        const size_t off = i * kMaxVideoPayload;
        const size_t len = std::min(kMaxVideoPayload, static_cast<size_t>(frameSize) - off);
        for (size_t b = 0; b < len; ++b)
            parity[b] ^= frameData[off + b];
    }
    w.putBytes({parity.data(), pxLen});
    return w.ok() ? w.size() : 0;
}

}  // namespace

bool packetizeFrame(const FrameInfo& info, std::span<const uint8_t> data, uint16_t session, std::atomic<uint64_t>& seq,
                    const std::function<void(std::span<const uint8_t>)>& send, uint16_t fecGroupSize) {
    if (data.empty() || data.size() > kMaxFrameSize)
        return false;
    const size_t fragCount = (data.size() + kMaxVideoPayload - 1) / kMaxVideoPayload;
    if (fragCount > UINT16_MAX)
        return false;

    std::array<uint8_t, kMaxDatagram> buf;
    for (size_t i = 0; i < fragCount; ++i) {
        const size_t n = buildFragment(buf, info, static_cast<uint32_t>(data.size()), static_cast<uint16_t>(i),
                                       static_cast<uint16_t>(fragCount), session, seq, data);
        if (!n)
            return false;
        ++seq;
        send({buf.data(), n});
    }

    const uint16_t group = std::clamp<uint16_t>(fecGroupSize, uint16_t{0}, kFecGroupMax);
    const uint16_t parityCount = fecParityCount(fragCount, group);
    for (uint16_t g = 0; g < parityCount; ++g) {
        const size_t n = buildParityFragment(buf, info, static_cast<uint32_t>(data.size()), g, parityCount, group,
                                             session, seq, data);
        if (!n)
            return false;
        ++seq;
        send({buf.data(), n});
    }
    return true;
}

}  // namespace remoteflash
