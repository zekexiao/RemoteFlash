#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "remoteflash/mailbox.h"
#include "remoteflash/reassembler.h"
#include "stream_client.h"

struct AVBufferRef;
struct AVCodecContext;
struct AVPacket;
struct SwsContext;

namespace remoteflash {

// One decoded picture converted to premultiplied BGRA pixels for a
// CoreAnimation layer. Copying to system memory is deliberate: CALayer cannot
// sample a VideoToolbox pixel buffer directly without a much larger Metal or
// AVSampleBuffer pipeline, and the conversion also covers software 4:4:4.
struct MacFrame {
    std::vector<uint8_t> bgra;
    int width = 0;
    int height = 0;
    int stride = 0;
    uint32_t frameId = 0;
    uint64_t captureTsUs = 0;  // host clock
};

class MacVideoDecoder {
public:
    MacVideoDecoder() = default;
    ~MacVideoDecoder();
    MacVideoDecoder(const MacVideoDecoder&) = delete;
    MacVideoDecoder& operator=(const MacVideoDecoder&) = delete;

    bool init(Codec codec, bool allowHardware = true);
    void close();
    bool ready() const { return ctx_ != nullptr; }
    Codec codec() const { return codec_; }
    bool hardwareAllowed() const;

    // Returns false when decoding cannot continue without a new key frame.
    // `out` stays empty when this input produced no displayable picture yet.
    bool decode(const CompleteFrame& in, std::shared_ptr<MacFrame>& out);

private:
    AVBufferRef* hwDevice_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* pkt_ = nullptr;
    SwsContext* sws_ = nullptr;
    int swsWidth_ = 0;
    int swsHeight_ = 0;
    int swsFormat_ = -1;
    Codec codec_ = Codec::Hevc;
    bool allowHardware_ = true;
    bool forceSoftware_ = false;
    std::array<uint64_t, 64> captureTs_{};
};

// Decode worker: consumes compressed frames from StreamClient and publishes
// the newest converted BGRA picture in `frames`. Owns its thread; start/stop
// mirror the Windows desktop decoder lifecycle.
class MacDecoder {
public:
    explicit MacDecoder(StreamClient& client) : client_(client) {}
    ~MacDecoder() { stop(); }
    MacDecoder(const MacDecoder&) = delete;
    MacDecoder& operator=(const MacDecoder&) = delete;

    void start(std::function<void()> onFrame);
    void stop();

    Mailbox<std::shared_ptr<MacFrame>> frames;

private:
    void loop();

    StreamClient& client_;
    std::thread th_;
    std::atomic<bool> run_{false};
    std::function<void()> onFrame_;
};

}  // namespace remoteflash
