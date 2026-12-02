#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "remoteflash/reassembler.h"

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace remoteflash {

// A decoded picture that stays on the GPU. For D3D11, frame->data[0] is the
// ID3D11Texture2D* (an NV12 texture array) and frame->data[1] the array slice.
struct DecodedFrame {
    AVFrame* frame = nullptr;
    uint32_t frameId = 0;
    uint64_t captureTsUs = 0;  // host clock

    DecodedFrame() = default;
    ~DecodedFrame();
    DecodedFrame(const DecodedFrame&) = delete;
    DecodedFrame& operator=(const DecodedFrame&) = delete;
};

// Hardware decoder (D3D11VA for now) that decodes on the renderer's device so
// frames can be sampled without a copy.
class VideoDecoder {
public:
    VideoDecoder() = default;
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    // `d3d11Device` is an ID3D11Device* with multithread protection enabled.
    // `allowHardware` false forces software decoding, which is how a stream
    // without a usable D3D11VA path (4:4:4) still gets pictures.
    bool init(Codec codec, void* d3d11Device, bool allowHardware = true);
    void close();
    bool ready() const { return ctx_ != nullptr; }
    Codec codec() const { return codec_; }
    bool allowHardware() const { return allowHardware_; }

    // Returns false when the decoder cannot continue without a key frame.
    // `out` stays empty if the decoder produced no picture for this input.
    bool decode(const CompleteFrame& in, std::shared_ptr<DecodedFrame>& out);

private:
    AVBufferRef* hwDevice_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    Codec codec_ = Codec::Hevc;
    bool allowHardware_ = true;
    std::array<uint64_t, 64> captureTs_{};
};

}  // namespace remoteflash
