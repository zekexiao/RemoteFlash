// D3D11VA decodes into a swap chain bound to a child HWND supplied by
// Avalonia's NativeControlHost.

#include "remoteflash/rf_ffi.h"

#include <algorithm>
#include <memory>
#include <mutex>

#include <windows.h>

#include "d3d11_video_renderer.h"
#include "decoder/desktop_decoder.h"
#include "keyboard_hook.h"
#include "rf_ffi_session.h"
#include "remoteflash/clock.h"

namespace {

struct WinSession final : FfiSession {
    std::shared_ptr<remoteflash::DesktopDecoder> decoder;
    std::unique_ptr<D3D11VideoRenderer> renderer;
    KeyboardHook keyboardHook;
    bool hookStarted = false;

    WinSession() : decoder(std::make_shared<remoteflash::DesktopDecoder>(client)) {}

    ~WinSession() override { shutdown(); }

    void shutdown() {
        std::lock_guard lock(lifecycleMutex);
        started = false;
        keyboardHook.setEnabled(false);
        keyboardHook.stop();
        if (decoder)
            decoder->stop();
        client.stop();
        renderer.reset();
    }

    // The decode callback runs on the DesktopDecoder thread. attach/detach
    // stop that thread before touching `renderer`, so the callback never
    // observes a half-destroyed swap chain. Callers hold lifecycleMutex.
    void startDecoder() {
        if (!started || !renderer || !decoder)
            return;
        // stop() drops the decoder's device reference, and setVideoWindow() is
        // the only other place that hands one over. A session that reconnects
        // while the video window stays attached never passes through
        // setVideoWindow(), so re-apply the device here; otherwise the decode
        // loop would drop every frame for lack of a device.
        decoder->setDevice(renderer->device());
        decoder->start([this] {
            auto frame = decoder->frames.take();
            if (!frame || !renderer)
                return;
            if (!renderer->render(**frame))
                return;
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

    void onStarted() override {
        if (!hookStarted)
            hookStarted = keyboardHook.start(&client);
        startDecoder();
    }

    void onStopping() override {
        keyboardHook.setEnabled(false);
        stopDecoder();
    }

    void setKeyboardCapture(bool enabled) override {
        if (hookStarted)
            keyboardHook.setEnabled(enabled);
    }

    void setVideoWindow(void* hwnd) override {
        std::lock_guard lock(lifecycleMutex);
        stopDecoder();
        if (!hwnd) {
            renderer.reset();
            return;
        }
        auto fresh = std::make_unique<D3D11VideoRenderer>();
        if (!fresh->attach(hwnd))
            return;
        renderer = std::move(fresh);
        decoder->setDevice(renderer->device());
        startDecoder();
    }
};

}  // namespace

FfiSessionOwner makeFfiSession() {
    return std::make_unique<WinSession>();
}
