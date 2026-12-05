#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

#include "remoteflash/mailbox.h"
#include "stream_client.h"
#include "video_decoder.h"

namespace remoteflash {

// Desktop (Windows) decode pipeline: consumes compressed frames from a
// StreamClient, decodes them with the D3D11VA VideoDecoder on the renderer's
// device, and publishes GPU-resident pictures in `frames` for the RHI
// renderer. Owns its worker thread; the IUnknown device reference is
// ref-counted so the decoder never outlives the render device it uses.
class DesktopDecoder {
public:
    explicit DesktopDecoder(StreamClient& client) : client_(client) {}
    ~DesktopDecoder() { stop(); }
    DesktopDecoder(const DesktopDecoder&) = delete;
    DesktopDecoder& operator=(const DesktopDecoder&) = delete;

    // `onFrame` fires on the decode thread whenever a new picture is ready.
    void start(std::function<void()> onFrame);
    void stop();

    // Called from the render thread once its ID3D11Device exists; decoding
    // starts after that. The device must have multithread protection enabled.
    void setDevice(void* d3d11Device);

    Mailbox<std::shared_ptr<DecodedFrame>> frames;

private:
    void loop();

    StreamClient& client_;
    std::thread th_;
    std::atomic<bool> run_{false};
    std::atomic<void*> device_{nullptr};
    std::function<void()> onFrame_;
};

}  // namespace remoteflash
