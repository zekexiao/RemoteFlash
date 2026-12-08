// Windows implementation of the shared rf_* C ABI.
//
// One handle owns a StreamClient, the D3D11VA decode loop and a D3D11 swap
// chain bound to a child HWND supplied by Avalonia's NativeControlHost. Input,
// clipboard, stats and host-key prompts mirror the Android implementation in
// avalonia/native/android/rf_ffi.cpp.

#include "remoteflash/rf_ffi.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "d3d11_video_renderer.h"
#include "decoder/desktop_decoder.h"
#include "keyboard_hook.h"
#include "rf_ffi_session.h"
#include "remoteflash/clock.h"
#include "remoteflash/hid_keyboard.h"
#include "remoteflash/log.h"
#include "remoteflash/protocol.h"
#include "stream_client.h"

namespace {

struct WinSession {
    remoteflash::StreamClient client;
    std::shared_ptr<remoteflash::DesktopDecoder> decoder;
    std::unique_ptr<D3D11VideoRenderer> renderer;
    KeyboardHook keyboardHook;
    bool hookStarted = false;
    std::atomic<bool> started{false};
    // Serializes start/stop/window attachment. The decode callback only runs
    // while this thread holds the decoder, and both detach and shutdown stop
    // it before touching `renderer`.
    std::mutex lifecycleMutex;

    WinSession() : decoder(std::make_shared<remoteflash::DesktopDecoder>(client)) {
        client.setCodecCaps(static_cast<uint8_t>(remoteflash::kCodecCapH264 | remoteflash::kCodecCapHevc |
                                                 remoteflash::kCodecCapChroma444));
    }

    ~WinSession() { shutdown(); }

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
        // stop() drops the decoder's device reference, and attachWindow() is
        // the only other place that hands one over. A session that reconnects
        // while the video window stays attached never passes through
        // attachWindow(), so re-apply the device here; otherwise the decode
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

    void attachWindow(void* hwnd) {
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

std::mutex sessionsMutex;
uintptr_t nextHandle = 1;
std::unordered_map<void*, std::unique_ptr<WinSession>> sessions;

WinSession* acquireSession(void* handle) {
    std::lock_guard lock(sessionsMutex);
    const auto found = sessions.find(handle);
    return found == sessions.end() ? nullptr : found->second.get();
}

}  // namespace

remoteflash::StreamClient* rfClient(void* h) {
    auto* s = acquireSession(h);
    return s ? &s->client : nullptr;
}

extern "C" {

RF_API void* rf_create() {
    std::lock_guard lock(sessionsMutex);
    void* handle = reinterpret_cast<void*>(nextHandle++);
    sessions.emplace(handle, std::make_unique<WinSession>());
    return handle;
}

RF_API void rf_destroy(void* h) {
    std::unique_ptr<WinSession> removed;
    {
        std::lock_guard lock(sessionsMutex);
        const auto found = sessions.find(h);
        if (found == sessions.end())
            return;
        removed = std::move(found->second);
        sessions.erase(found);
    }
    // ~WinSession joins the decode and network threads.
}

RF_API int rf_start(void* h, const char* host, int port, const char* password, const char* relay, const char* relay_key,
                    const char* id, const void* account_ticket, int account_ticket_len, int force_relay, int codec_caps,
                    int relay_tcp_only, const char* proxy_host, int proxy_port, int proxy_socks5,
                    rf_relay_proxy_resolver forwarder_proxy_resolver) {
    auto* s = acquireSession(h);
    if (!s)
        return 0;
    std::lock_guard lock(s->lifecycleMutex);
    if (codec_caps != 0)
        s->client.setCodecCaps(static_cast<uint8_t>(codec_caps));
    std::vector<uint8_t> ticket;
    if (account_ticket && account_ticket_len > 0)
        ticket.assign(static_cast<const uint8_t*>(account_ticket),
                      static_cast<const uint8_t*>(account_ticket) + account_ticket_len);
    s->client.setRelayCredential(relay_key ? relay_key : "", std::move(ticket));
    const bool ok = s->client.start(
        host ? host : "", static_cast<uint16_t>(port), password ? password : "", relay ? relay : "", id ? id : "",
        force_relay != 0, relay_tcp_only != 0,
        {proxy_host ? proxy_host : "", static_cast<uint16_t>(proxy_port), proxy_socks5 != 0}, forwarder_proxy_resolver);
    if (ok) {
        s->started = true;
        if (!s->hookStarted)
            s->hookStarted = s->keyboardHook.start(&s->client);
        s->startDecoder();
    }
    return ok ? 1 : 0;
}

RF_API void rf_stop(void* h) {
    if (auto* s = acquireSession(h)) {
        std::lock_guard lock(s->lifecycleMutex);
        s->started = false;
        s->keyboardHook.setEnabled(false);
        s->stopDecoder();
        s->client.stop();
    }
}

RF_API void rf_set_video_window(void* h, void* hwnd) {
    if (auto* s = acquireSession(h))
        s->attachWindow(hwnd);
}

RF_API void rf_set_android_surface(void* h, void* jni_env, void* surface) {
    (void)h;
    (void)jni_env;
    (void)surface;
}

RF_API int rf_android_codec_caps(void) {
    return 0;
}

RF_API void rf_set_keyboard_capture(void* h, int enabled) {
    if (auto* s = acquireSession(h)) {
        if (s->hookStarted)
            s->keyboardHook.setEnabled(enabled != 0);
    }
}

}  // extern "C"
