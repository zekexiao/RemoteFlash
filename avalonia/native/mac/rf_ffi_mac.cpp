// macOS implementation of the shared rf_* C ABI.
//
// The session, input, clipboard, file-transfer and stats surface mirrors the
// Windows implementation. Video uses FFmpeg (VideoToolbox when available) and
// presents BGRA frames through the RFVideoView created by the managed head.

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

#include "mac_decoder.h"
#include "remoteflash/clock.h"
#include "remoteflash/hid_keyboard.h"
#include "remoteflash/log.h"
#include "remoteflash/protocol.h"
#include "stream_client.h"

namespace {

struct MacSession {
    remoteflash::StreamClient client;
    std::shared_ptr<remoteflash::MacDecoder> decoder;
    std::atomic<void*> videoView{nullptr};
    std::atomic<bool> started{false};
    // Serializes start/stop/window attachment. The decode callback only runs
    // while this thread holds the decoder, and both detach and shutdown stop
    // it before touching `videoView`.
    std::mutex lifecycleMutex;

    MacSession() : decoder(std::make_shared<remoteflash::MacDecoder>(client)) {
        client.setCodecCaps(static_cast<uint8_t>(remoteflash::kCodecCapH264 | remoteflash::kCodecCapHevc |
                                                 remoteflash::kCodecCapChroma444));
    }

    ~MacSession() { shutdown(); }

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

    void attachWindow(void* view) {
        std::lock_guard lock(lifecycleMutex);
        stopDecoder();
        videoView = view;
        startDecoder();
        if (view)
            client.requestKeyFrame();
    }
};

std::mutex sessionsMutex;
uintptr_t nextHandle = 1;
std::unordered_map<void*, std::unique_ptr<MacSession>> sessions;

MacSession* acquireSession(void* handle) {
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
    sessions.emplace(handle, std::make_unique<MacSession>());
    return handle;
}

RF_API void rf_destroy(void* h) {
    std::unique_ptr<MacSession> removed;
    {
        std::lock_guard lock(sessionsMutex);
        const auto found = sessions.find(h);
        if (found == sessions.end())
            return;
        removed = std::move(found->second);
        sessions.erase(found);
    }
}

RF_API void rf_set_state_dir(void* h, const char* dir) {
    if (auto* s = acquireSession(h); s && dir)
        s->client.setStateDir(dir);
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
        s->stopDecoder();
        s->client.stop();
    }
}

RF_API void rf_set_video_window(void* h, void* view) {
    if (auto* s = acquireSession(h))
        s->attachWindow(view);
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
    // macOS does not let an ordinary application suppress Cmd+Tab, Mission
    // Control or other system shortcuts. Normal keys still reach Avalonia and
    // are forwarded by the shared SessionView, so capture is a no-op here.
    (void)h;
    (void)enabled;
}

RF_API void rf_post_text(void* h, const char* utf8) {
    auto* s = acquireSession(h);
    if (!s || !utf8)
        return;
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
