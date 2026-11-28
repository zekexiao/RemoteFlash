#pragma once

#include <d3d11.h>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

#include "remoteflash/protocol.h"

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace remoteflash {

struct EncoderConfig {
    int width = 0;
    int height = 0;
    int fps = 144;
    int64_t bitrate = 30'000'000;
    Codec codec = Codec::Hevc;
    unsigned vendorId = 0;  // PCI vendor of the capture adapter, picks the encoder
};

// Low-latency hardware encoder (AMF / NVENC through FFmpeg) fed with NV12
// D3D11 textures that live on the capture device.
class FfmpegEncoder {
public:
    using Output = std::function<void(std::span<const uint8_t> data, bool key, uint64_t captureTsUs)>;

    FfmpegEncoder() = default;
    ~FfmpegEncoder();
    FfmpegEncoder(const FfmpegEncoder&) = delete;
    FfmpegEncoder& operator=(const FfmpegEncoder&) = delete;

    bool init(ID3D11Device* device, const EncoderConfig& cfg);
    void close();

    // A frame from the encoder's texture pool; data[0] is the ID3D11Texture2D*.
    // The caller owns it (av_frame_free).
    AVFrame* acquireFrame();
    // Queues a frame for encoding. Hardware encoders are pipelined: one frame
    // takes longer than a frame interval at high rates, so this does not wait
    // for the result. The same frame may be submitted again later (e.g. to
    // resend a key frame).
    bool submit(AVFrame* frame, bool forceKey, uint64_t captureTsUs);
    // Hands out every packet that is ready, without waiting for frames that
    // are still being encoded.
    bool poll(const Output& out);
    int inFlight() const { return static_cast<int>(pts_ - received_); }
    // NVENC picks up these fields with its native reconfigure API. AMF does
    // not, so callers must reopen AMF encoders instead.
    bool supportsRuntimeBitrate() const;
    bool setBitrate(int64_t bitrate);

    const std::string& name() const { return name_; }

private:
    bool open(const char* encoderName, const EncoderConfig& cfg);

    AVBufferRef* hwDevice_ = nullptr;
    AVBufferRef* hwFrames_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    int64_t pts_ = 0;
    int64_t received_ = 0;
    std::array<uint64_t, 64> captureTs_{};
    std::string name_;
};

}  // namespace remoteflash
