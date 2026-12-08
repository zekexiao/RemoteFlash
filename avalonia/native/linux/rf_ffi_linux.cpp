// Linux (X11) implementation of the platform half of the rf_* C ABI.
//
// One handle owns a StreamClient, the FFmpeg decode thread and an X11
// presenter bound to a child window created by rf_x11_create_video_window
// inside Avalonia's NativeControlHost. The shared calls (input, clipboard,
// stats, ...) are in common/rf_ffi_common.cpp.

#include <X11/Xlib.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "linux_decoder.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "remoteflash/protocol.h"
#include "remoteflash/rf_ffi.h"
#include "rf_ffi_session.h"
#include "stream_client.h"
#include "x11_keyboard.h"
#include "x11_video_renderer.h"

namespace {

struct LinuxSession {
    remoteflash::StreamClient client;
    std::unique_ptr<remoteflash::LinuxDecoder> decoder;
    std::unique_ptr<remoteflash::X11VideoRenderer> renderer;
    X11KeyboardGrab keyboard;
    bool keyboardStarted = false;
    unsigned long window = 0;
    std::atomic<bool> started{false};
    // Serializes start/stop/window attachment; the decode callback only runs
    // while the decoder thread is alive, and both detach and shutdown stop it
    // before touching `renderer`.
    std::mutex lifecycleMutex;

    LinuxSession() : decoder(std::make_unique<remoteflash::LinuxDecoder>(client)) {
        client.setCodecCaps(static_cast<uint8_t>(remoteflash::kCodecCapH264 | remoteflash::kCodecCapHevc |
                                                 remoteflash::kCodecCapChroma444));
    }

    ~LinuxSession() {
        std::lock_guard lock(lifecycleMutex);
        started = false;
        keyboard.stop();
        decoder->stop();
        client.stop();
        renderer.reset();
    }

    void startDecoder() {
        if (!started || !renderer)
            return;
        decoder->start(
            [this] {
                auto frame = decoder->frames.take();
                if (!frame)
                    return;
                const uint64_t captureTsUs = (*frame)->captureTsUs;
                if (!renderer || !renderer->render(std::move(*frame), cursor()))
                    return;
                ++client.stats.framesRendered;
                const int64_t latency =
                    static_cast<int64_t>(remoteflash::nowUs()) - static_cast<int64_t>(client.toLocalUs(captureTsUs));
                client.stats.renderLatencyUs += static_cast<uint64_t>(std::max<int64_t>(latency, 0));
            },
            [this] {
                if (renderer)
                    renderer->refresh(cursor());
            });
    }

    remoteflash::RemoteCursor cursor() const {
        remoteflash::RemoteCursor c;
        c.visible = client.stats.cursorVisible.load();
        c.x = client.stats.cursorX.load() / 65535.0;
        c.y = client.stats.cursorY.load() / 65535.0;
        c.shape = static_cast<int>(client.stats.cursorShape.load());
        return c;
    }

    void attachWindow(unsigned long xid) {
        std::lock_guard lock(lifecycleMutex);
        decoder->stop();
        renderer.reset();
        window = xid;
        keyboard.setWindow(xid);
        if (!xid)
            return;
        auto fresh = std::make_unique<remoteflash::X11VideoRenderer>();
        if (!fresh->attach(xid))
            return;
        renderer = std::move(fresh);
        startDecoder();
    }
};

std::mutex sessionsMutex;
uintptr_t nextHandle = 1;
std::unordered_map<void*, std::unique_ptr<LinuxSession>> sessions;

LinuxSession* acquireSession(void* handle) {
    std::lock_guard lock(sessionsMutex);
    const auto found = sessions.find(handle);
    return found == sessions.end() ? nullptr : found->second.get();
}

// Video windows are created on a process-wide connection that stays open:
// X destroys a client's windows when its connection closes. windowMutex
// keeps it single-threaded.
std::mutex windowMutex;
Display* windowDisplay() {
    static Display* dpy = XOpenDisplay(nullptr);
    return dpy;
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
    sessions.emplace(handle, std::make_unique<LinuxSession>());
    return handle;
}

RF_API void rf_destroy(void* h) {
    std::unique_ptr<LinuxSession> removed;
    {
        std::lock_guard lock(sessionsMutex);
        const auto found = sessions.find(h);
        if (found == sessions.end())
            return;
        removed = std::move(found->second);
        sessions.erase(found);
    }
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
        if (!s->keyboardStarted)
            s->keyboardStarted = s->keyboard.start(&s->client);
        s->startDecoder();
    }
    return ok ? 1 : 0;
}

RF_API void rf_stop(void* h) {
    if (auto* s = acquireSession(h)) {
        std::lock_guard lock(s->lifecycleMutex);
        s->started = false;
        s->keyboard.setEnabled(false);
        s->decoder->stop();
        s->client.stop();
    }
}

RF_API void rf_set_video_window(void* h, void* window) {
    if (auto* s = acquireSession(h))
        s->attachWindow(static_cast<unsigned long>(reinterpret_cast<uintptr_t>(window)));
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
    if (auto* s = acquireSession(h); s && s->keyboardStarted)
        s->keyboard.setEnabled(enabled != 0);
}

RF_API unsigned long rf_x11_create_video_window(unsigned long parent) {
    std::lock_guard lock(windowMutex);
    Display* dpy = windowDisplay();
    if (!dpy || !parent)
        return 0;
    // InputOutput child with the parent's visual. No input mask is selected,
    // so pointer events propagate to Avalonia's window underneath.
    const Window w = XCreateSimpleWindow(dpy, parent, 0, 0, 1, 1, 0, 0, BlackPixel(dpy, DefaultScreen(dpy)));
    XSetWindowAttributes attrs{};
    attrs.do_not_propagate_mask = 0;
    attrs.background_pixel = BlackPixel(dpy, DefaultScreen(dpy));
    XChangeWindowAttributes(dpy, w, CWDontPropagate | CWBackPixel, &attrs);
    XMapWindow(dpy, w);
    XSync(dpy, False);
    return w;
}

RF_API void rf_x11_destroy_video_window(unsigned long window) {
    std::lock_guard lock(windowMutex);
    if (Display* dpy = windowDisplay(); dpy && window) {
        XDestroyWindow(dpy, window);
        XSync(dpy, False);
    }
}

RF_API void rf_x11_activate_window(unsigned long window) {
    std::lock_guard lock(windowMutex);
    Display* dpy = windowDisplay();
    if (!dpy || !window)
        return;
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = window;
    ev.xclient.message_type = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = 2;  // source indication: pager / user request
    ev.xclient.data.l[1] = CurrentTime;
    XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    XFlush(dpy);
}

}  // extern "C"
