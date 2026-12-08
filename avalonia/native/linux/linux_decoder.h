#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

#include "remoteflash/mailbox.h"
#include "stream_client.h"

struct AVFrame;

namespace remoteflash {

// A decoded picture in system memory (YUV420P, NV12 or YUV444P).
struct CpuFrame {
    AVFrame* frame = nullptr;
    uint64_t captureTsUs = 0;  // host clock

    explicit CpuFrame(AVFrame* decoded) : frame(decoded) {}
    ~CpuFrame();
    CpuFrame(const CpuFrame&) = delete;
    CpuFrame& operator=(const CpuFrame&) = delete;
};

// Linux decode pipeline: pulls compressed frames from the StreamClient and
// decodes them with FFmpeg on its own thread, VAAPI first (copied back to
// system memory for the X11 presenter) and software otherwise.
class LinuxDecoder {
public:
    explicit LinuxDecoder(StreamClient& client) : client_(client) {}
    ~LinuxDecoder() { stop(); }
    LinuxDecoder(const LinuxDecoder&) = delete;
    LinuxDecoder& operator=(const LinuxDecoder&) = delete;

    // `onFrame` fires on the decode thread whenever a new picture is ready;
    // `onIdle` fires about every 16 ms while no frame arrives, so the
    // presenter can move the remote pointer over a static picture.
    void start(std::function<void()> onFrame, std::function<void()> onIdle);
    void stop();

    Mailbox<std::shared_ptr<CpuFrame>> frames;

private:
    void loop();

    StreamClient& client_;
    std::thread th_;
    std::atomic<bool> run_{false};
    std::function<void()> onFrame_;
    std::function<void()> onIdle_;
};

}  // namespace remoteflash
