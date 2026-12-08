// FFmpeg (VideoToolbox when available) decodes into the RFVideoView created
// by the managed head.

#include "remoteflash/rf_ffi.h"

#include <algorithm>
#include <memory>
#include <mutex>

#include "mac_decoder.h"
#include "remoteflash/clock.h"
#include "rf_ffi_session.h"

namespace {

struct MacSession final : FfiSession {
    std::shared_ptr<remoteflash::MacDecoder> decoder;
    std::atomic<void*> videoView{nullptr};

    MacSession() : decoder(std::make_shared<remoteflash::MacDecoder>(client)) {}

    ~MacSession() override { shutdown(); }

    void shutdown() {
        std::lock_guard lock(lifecycleMutex);
        started = false;
        if (decoder)
            decoder->stop();
        client.stop();
        videoView = nullptr;
    }

    // Runs on the decode thread. attach/detach stop that thread before
    // changing `videoView`, so the pointer cannot become stale here.
    void startDecoder() {
        if (!started || !videoView.load() || !decoder)
            return;
        decoder->start([this] {
            auto frame = decoder->frames.take();
            void* view = videoView.load();
            if (!frame || !*frame || !view)
                return;
            rf_mac_display_frame(view, (*frame)->bgra.data(), (*frame)->width, (*frame)->height, (*frame)->stride);
            ++client.stats.framesRendered;
            const int64_t latency = static_cast<int64_t>(remoteflash::nowUs()) -
                                    static_cast<int64_t>(client.toLocalUs((*frame)->captureTsUs));
            client.stats.renderLatencyUs += static_cast<uint64_t>(std::max<int64_t>(latency, 0));
        });
    }

    void stopDecoder() {
        if (decoder)
            decoder->stop();
    }

    void onStarted() override { startDecoder(); }
    void onStopping() override { stopDecoder(); }

    void setVideoWindow(void* view) override {
        std::lock_guard lock(lifecycleMutex);
        stopDecoder();
        videoView = view;
        startDecoder();
        if (view)
            client.requestKeyFrame();
    }
};

}  // namespace

FfiSessionOwner makeFfiSession() {
    return std::make_unique<MacSession>();
}
