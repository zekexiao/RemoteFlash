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

bool packetizeFrame(const FrameInfo& info, std::span<const uint8_t> data, uint16_t session, std::atomic<uint64_t>& seq,
                    const std::function<void(std::span<const uint8_t>)>& send) {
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
    return true;
}

}  // namespace remoteflash
