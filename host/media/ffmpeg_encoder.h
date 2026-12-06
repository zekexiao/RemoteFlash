#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "media.h"

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace remoteflash::media::windows {

class FfmpegFrame final : public Frame {
public:
    FfmpegFrame();
    ~FfmpegFrame() override;
    FfmpegFrame(const FfmpegFrame&) = delete;
    FfmpegFrame& operator=(const FfmpegFrame&) = delete;

    bool valid() const { return frame_ != nullptr; }
    AVFrame* get() { return frame_; }
    void* nativeHandle() noexcept override;
    bool cpuPlanes(PlaneView* planes, int count) noexcept override;

private:
    AVFrame* frame_ = nullptr;
};

// Low-latency hardware encoder (AMF / NVENC through FFmpeg). 4:2:0 and gray
// frames are NV12 D3D11 textures on the capture device; 4:4:4 has no texture
// path in FFmpeg 8 and uses planar YUV444P system memory instead.
class FfmpegEncoder final : public VideoEncoder {
public:
    FfmpegEncoder() = default;
    ~FfmpegEncoder() override;
    FfmpegEncoder(const FfmpegEncoder&) = delete;
    FfmpegEncoder& operator=(const FfmpegEncoder&) = delete;

    bool initialize(const FrameSource& source, const EncoderConfig& config) override;
    void close() override;
    FramePtr acquireFrame() override;
    bool submit(Frame& frame, bool forceKey, uint64_t captureTsUs) override;
    bool poll(const Output& output) override;
    int inFlight() const override { return static_cast<int>(pts_ - received_); }
    bool supportsRuntimeBitrate() const override;
    bool setBitrate(int64_t bitrate) override;
    const std::string& name() const override { return name_; }

private:
    bool open(const char* encoderName, const EncoderConfig& config);
    bool openCpu(const char* encoderName, const EncoderConfig& config);

    AVBufferRef* hwDevice_ = nullptr;
    AVBufferRef* hwFrames_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    int64_t pts_ = 0;
    int64_t received_ = 0;
    std::array<uint64_t, 64> captureTs_{};
    std::string name_;
    bool cpuFrames_ = false;
    int width_ = 0;
    int height_ = 0;
};

// Probes FFmpeg's vendor encoders without creating a device or a stream.
EncoderCaps probeEncoderCaps(unsigned vendorId);

}  // namespace remoteflash::media::windows
