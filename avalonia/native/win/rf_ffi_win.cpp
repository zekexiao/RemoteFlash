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

char* copyString(const std::string& text) {
    char* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out)
        std::memcpy(out, text.c_str(), text.size() + 1);
    return out;
}

}  // namespace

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

RF_API void rf_set_state_dir(void* h, const char* dir) {
    if (auto* s = acquireSession(h); s && dir)
        s->client.setStateDir(dir);
}

RF_API int rf_start(void* h, const char* host, int port, const char* password, const char* relay, const char* relay_key,
                    const char* id, const void* account_ticket, int account_ticket_len, int force_relay,
                    int codec_caps) {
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
    const bool ok = s->client.start(host ? host : "", static_cast<uint16_t>(port), password ? password : "",
                                    relay ? relay : "", id ? id : "", force_relay != 0);
    if (ok) {
        s->started = true;
        if (!s->hookStarted)
            s->hookStarted = s->keyboardHook.start(&s->client);
        s->startDecoder();
    }
    return ok ? 1 : 0;
}

RF_API void rf_set_account_ticket(void* h, const void* account_ticket, int account_ticket_len) {
    auto* s = acquireSession(h);
    if (!s || !account_ticket || account_ticket_len <= 0)
        return;
    const auto* bytes = static_cast<const uint8_t*>(account_ticket);
    s->client.setAccountTicket(std::vector<uint8_t>(bytes, bytes + account_ticket_len));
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

RF_API void rf_mouse_move(void* h, double x, double y) {
    if (auto* s = acquireSession(h))
        s->client.postMouseMove(static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_mouse_button(void* h, int button, int down, double x, double y) {
    if (auto* s = acquireSession(h))
        s->client.postMouseButton(button, down != 0, static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_wheel(void* h, int dx, int dy, double x, double y) {
    if (auto* s = acquireSession(h))
        s->client.postWheel(dx, dy, static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_key_hid(void* h, int page, int usage, int down) {
    if (auto* s = acquireSession(h))
        s->client.postKey(static_cast<uint16_t>(page), static_cast<uint16_t>(usage), down != 0);
}

RF_API void rf_key(void* h, int scan, int down) {
    auto* s = acquireSession(h);
    if (!s)
        return;
    const uint8_t code = static_cast<uint8_t>(scan & 0xFF);
    const bool extended = (scan & 0xFF00) == 0xE000;
    const auto usage = remoteflash::hidScanToUsage(code, extended);
    if (usage)
        s->client.postKey(remoteflash::kHidPageKeyboard, *usage, down != 0);
}

RF_API void rf_release_all(void* h) {
    if (auto* s = acquireSession(h))
        s->client.postReleaseAll();
}

RF_API void rf_set_keyboard_capture(void* h, int enabled) {
    if (auto* s = acquireSession(h)) {
        if (s->hookStarted)
            s->keyboardHook.setEnabled(enabled != 0);
    }
}

RF_API void rf_post_text(void* h, const char* utf8) {
    auto* s = acquireSession(h);
    if (!s || !utf8)
        return;
    // v3 separates committed text from structural edits; keep the same
    // control-character mapping as the Android binding.
    std::string run;
    auto flush = [&] {
        if (!run.empty()) {
            s->client.postCommitText(std::move(run));
            run.clear();
        }
    };
    for (const char ch : std::string(utf8)) {
        uint8_t action = 0;
        if (ch == '\b')
            action = static_cast<uint8_t>(remoteflash::EditAction::Backspace);
        else if (ch == '\r' || ch == '\n')
            action = static_cast<uint8_t>(remoteflash::EditAction::Enter);
        else if (ch == '\t')
            action = static_cast<uint8_t>(remoteflash::EditAction::Tab);
        if (action) {
            flush();
            s->client.postEdit(action);
        } else {
            run.push_back(ch);
        }
    }
    flush();
}

RF_API void rf_set_config(void* h, int bitrate_mbps, int fps, int codec, int chroma) {
    if (auto* s = acquireSession(h)) {
        const uint8_t codecPref = codec < 0 ? remoteflash::kMediaCodecAuto : static_cast<uint8_t>(codec);
        const uint8_t chromaPref = chroma < 0 ? remoteflash::kMediaChromaAuto : static_cast<uint8_t>(chroma + 1);
        s->client.setSessionConfig(bitrate_mbps > 0 ? static_cast<uint32_t>(bitrate_mbps) : 0, fps > 0 ? fps : 0,
                                   codecPref, chromaPref);
        s->client.setClipboardSyncEnabled(true);
    }
}

RF_API int rf_fill_media_info(void* h, int64_t* out) {
    auto* s = acquireSession(h);
    if (!s || !out)
        return 0;
    const auto info = s->client.mediaInfo();
    if (!info)
        return 0;
    out[0] = info->codecCaps;
    out[1] = info->chromaCaps;
    out[2] = info->maxFps;
    out[3] = info->maxBitrateMbps;
    return 1;
}

RF_API void rf_send_file(void* h, const char* path) {
    if (auto* s = acquireSession(h); s && path && *path)
        s->client.sendFile(path);
}

RF_API int rf_file_progress(void* h, int64_t* out) {
    auto* s = acquireSession(h);
    if (!s || !out)
        return 0;
    out[0] = static_cast<int64_t>(s->client.fileBytesDone.load());
    out[1] = static_cast<int64_t>(s->client.fileBytesTotal.load());
    out[2] = static_cast<int64_t>(s->client.fileQueueCount.load());
    return 1;
}

RF_API int rf_file_fail_reason(void* h) {
    auto* s = acquireSession(h);
    return s ? s->client.fileFailReason.load() : 0;
}

RF_API char* rf_current_file_name(void* h) {
    auto* s = acquireSession(h);
    if (!s)
        return nullptr;
    return copyString(s->client.currentFileName());
}

RF_API int rf_post_clipboard(void* h, const char* utf8) {
    auto* s = acquireSession(h);
    if (!s || !utf8 || !*utf8)
        return 0;
    if (!s->client.stats.activated.load() || !(s->client.effectiveAllow() & remoteflash::kCapClipToHost))
        return 0;
    if (std::strlen(utf8) > remoteflash::kClipTextMaxBytes)
        return -1;
    s->client.postClipboardText(utf8);
    return 1;
}

RF_API char* rf_fetch_clipboard(void* h) {
    auto* s = acquireSession(h);
    if (!s)
        return nullptr;
    const auto update = s->client.fetchClipboardUpdate();
    if (!update)
        return nullptr;
    const std::string text =
        update->mode == static_cast<uint8_t>(remoteflash::ClipMode::Clear) ? std::string() : update->utf8;
    s->client.reportClipboardResult(update->clock, remoteflash::ClipStatus::Applied);
    return copyString(text);
}

RF_API void rf_free_string(char* p) {
    std::free(p);
}

RF_API int rf_fill_stats(void* h, int64_t* out) {
    auto* s = acquireSession(h);
    if (!s || !out)
        return 0;
    auto& st = s->client.stats;
    out[0] = static_cast<int64_t>(st.framesDecoded.exchange(0));
    out[1] = static_cast<int64_t>(st.framesRendered.exchange(0));
    out[2] = static_cast<int64_t>(st.bytes.exchange(0));
    out[3] = static_cast<int64_t>(st.rttUs.load());
    out[4] = st.videoWidth.load();
    out[5] = st.videoHeight.load();
    out[6] = static_cast<int64_t>(st.decodeTimeUs.exchange(0));
    out[7] = static_cast<int64_t>(st.decodedLatencyUs.exchange(0));
    out[8] = static_cast<int64_t>(st.packetsLost.load());
    out[9] = static_cast<int64_t>(st.lossEvents.load());
    out[10] = static_cast<int64_t>(st.backlogDrops.load());
    out[11] = static_cast<int64_t>(st.nacksSent.load());
    out[12] = st.cursorX.load();
    out[13] = st.cursorY.load();
    out[14] = st.cursorVisible.load() ? 1 : 0;
    out[15] = st.cursorShape.load();
    out[16] = st.activated.load() ? 1 : 0;
    out[17] = st.failReason.load();
    out[18] = st.pathKind.load();
    out[19] = st.qualityScore.load();
    out[20] = st.pathLossPermille.load();
    out[21] = static_cast<int64_t>(st.jitterUs.load());
    return 1;
}

RF_API int rf_cursor(void* h, int64_t* out) {
    auto* s = acquireSession(h);
    if (!s || !out)
        return 0;
    auto& st = s->client.stats;
    out[0] = st.cursorX.load();
    out[1] = st.cursorY.load();
    out[2] = st.cursorVisible.load() ? 1 : 0;
    out[3] = st.cursorShape.load();
    return 1;
}

RF_API int rf_state(void* h) {
    auto* s = acquireSession(h);
    if (!s)
        return 0;
    auto& st = s->client.stats;
    return (st.failReason.load() << 8) | (st.activated.load() ? 1 : 0);
}

RF_API int rf_connect_stage(void* h) {
    auto* s = acquireSession(h);
    if (!s)
        return remoteflash::kConnectIdle;
    return s->client.stats.connectStage.load();
}

RF_API void rf_request_key_frame(void* h) {
    if (auto* s = acquireSession(h))
        s->client.requestKeyFrame();
}

RF_API void rf_network_changed(void* h) {
    if (auto* s = acquireSession(h))
        s->client.notifyNetworkChanged();
}

RF_API char* rf_host_key_prompt(void* h) {
    auto* s = acquireSession(h);
    if (!s)
        return nullptr;
    const auto prompt = s->client.hostKeyPrompt();
    if (!prompt)
        return nullptr;
    return copyString(prompt->target + "\n" + prompt->fingerprint);
}

RF_API void rf_respond_host_key(void* h, int accept) {
    if (auto* s = acquireSession(h))
        s->client.respondHostKey(accept != 0);
}

}  // extern "C"
