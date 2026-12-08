// Android implementation of the shared rf_* C ABI. Everything the managed
// Avalonia UI drives goes through these functions; the video Surface arrives
// over JNI because a Java jobject cannot cross a plain C ABI.
//
// Memory rule: strings returned by rf_* are malloc'ed; the caller must release
// them with rf_free_string.

#include <jni.h>

#include <android/native_window.h>
#include <android/native_window_jni.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "session_holder.h"
#include "remoteflash/hid_keyboard.h"
#include "remoteflash/protocol.h"

namespace {
std::mutex sessionsMutex;
uintptr_t nextHandle = 1;
std::unordered_map<void*, std::shared_ptr<SessionHolder>> sessions;
}  // namespace

std::shared_ptr<SessionHolder> acquireSession(void* handle) {
    std::lock_guard lock(sessionsMutex);
    const auto found = sessions.find(handle);
    return found == sessions.end() ? nullptr : found->second;
}

extern "C" {

__attribute__((visibility("default"))) void* rf_create() {
    std::lock_guard lock(sessionsMutex);
    void* handle = reinterpret_cast<void*>(nextHandle++);
    sessions.emplace(handle, std::make_shared<SessionHolder>());
    return handle;
}

__attribute__((visibility("default"))) void rf_destroy(void* h) {
    decltype(sessions)::node_type removed;
    {
        std::lock_guard lock(sessionsMutex);
        removed = sessions.extract(h);
    }
}

__attribute__((visibility("default"))) void rf_set_state_dir(void* h, const char* dir) {
    if (auto s = acquireSession(h); s && dir)
        s->client.setStateDir(dir);
}

__attribute__((visibility("default"))) int rf_start(void* h, const char* host, int port, const char* password,
                                                    const char* relay, const char* relay_key, const char* id,
                                                    const void* account_ticket, int account_ticket_len, int forceRelay,
                                                    int codecCaps, int relayTcpOnly, const char* proxyHost,
                                                    int proxyPort, int proxySocks5,
                                                    remoteflash::RelayProxyResolver forwarderProxyResolver) {
    auto s = acquireSession(h);
    if (!s)
        return 0;
    if (codecCaps != 0)
        s->client.setCodecCaps(static_cast<uint8_t>(codecCaps));
    std::vector<uint8_t> ticket;
    if (account_ticket && account_ticket_len > 0)
        ticket.assign(static_cast<const uint8_t*>(account_ticket),
                      static_cast<const uint8_t*>(account_ticket) + account_ticket_len);
    s->client.setRelayCredential(relay_key ? relay_key : "", std::move(ticket));
    const bool ok = s->client.start(host ? host : "", static_cast<uint16_t>(port), password ? password : "",
                                    relay ? relay : "", id ? id : "", forceRelay != 0, relayTcpOnly != 0,
                                    {proxyHost ? proxyHost : "", static_cast<uint16_t>(proxyPort), proxySocks5 != 0},
                                    forwarderProxyResolver);
    if (ok)
        s->startDecode();
    return ok ? 1 : 0;
}

// Replaces the signed control-plane ticket used by later rendezvous lookups.
// The UI refreshes it before expires_at so a session that reconnects after the
// original ticket expired is not rejected.
__attribute__((visibility("default"))) void rf_set_account_ticket(void* h, const void* account_ticket,
                                                                  int account_ticket_len) {
    auto s = acquireSession(h);
    if (!s || !account_ticket || account_ticket_len <= 0)
        return;
    const auto* bytes = static_cast<const uint8_t*>(account_ticket);
    s->client.setAccountTicket(std::vector<uint8_t>(bytes, bytes + account_ticket_len));
}

__attribute__((visibility("default"))) void rf_stop(void* h) {
    if (auto s = acquireSession(h)) {
        s->stopDecode();
        s->client.stop();
    }
}

__attribute__((visibility("default"))) void rf_mouse_move(void* h, double x, double y) {
    if (auto s = acquireSession(h))
        s->client.postMouseMove(static_cast<float>(x), static_cast<float>(y));
}

__attribute__((visibility("default"))) void rf_mouse_button(void* h, int button, int down, double x, double y) {
    if (auto s = acquireSession(h))
        s->client.postMouseButton(button, down != 0, static_cast<float>(x), static_cast<float>(y));
}

__attribute__((visibility("default"))) void rf_wheel(void* h, int dx, int dy, double x, double y) {
    if (auto s = acquireSession(h))
        s->client.postWheel(dx, dy, static_cast<float>(x), static_cast<float>(y));
}

__attribute__((visibility("default"))) void rf_key(void* h, int scan, int down) {
    auto s = acquireSession(h);
    if (!s)
        return;
    const uint8_t code = static_cast<uint8_t>(scan & 0xFF);
    const bool extended = (scan & 0xFF00) == 0xE000;
    const auto usage = remoteflash::hidScanToUsage(code, extended);
    if (usage)
        s->client.postKey(remoteflash::kHidPageKeyboard, *usage, down != 0);
}

// Layout-independent physical key. Avalonia's PhysicalKey maps directly to USB
// HID usage, so the shared UI never builds Windows scan codes.
__attribute__((visibility("default"))) void rf_key_hid(void* h, int page, int usage, int down) {
    if (auto s = acquireSession(h))
        s->client.postKey(static_cast<uint16_t>(page), static_cast<uint16_t>(usage), down != 0);
}

__attribute__((visibility("default"))) void rf_release_all(void* h) {
    if (auto s = acquireSession(h))
        s->client.postReleaseAll();
}

__attribute__((visibility("default"))) void rf_set_keyboard_capture(void* h, int enabled) {
    (void)h;
    (void)enabled;  // the Android IME owns input; no global hook exists
}

// Windows-only attachment points; the Android build exposes them so one P/Invoke
// surface compiles on every platform.
__attribute__((visibility("default"))) void rf_set_video_window(void*, void*) {}

__attribute__((visibility("default"))) void rf_set_android_surface(void* h, void* jni_env, void* surface) {
    auto s = acquireSession(h);
    if (!s)
        return;
    ANativeWindow* win =
        surface ? ANativeWindow_fromSurface(static_cast<JNIEnv*>(jni_env), static_cast<jobject>(surface)) : nullptr;
    s->setWindow(win);            // takes over the reference; null clears
    s->client.requestKeyFrame();  // surface change always means decoder reinit
}

__attribute__((visibility("default"))) int rf_android_codec_caps(void) {
    return 0;  // unknown; the Android head queries MediaCodecList itself
}

__attribute__((visibility("default"))) void rf_post_text(void* h, const char* utf8) {
    auto s = acquireSession(h);
    if (!s || !utf8)
        return;
    // v3 separates committed text from structural edits. The IME diff routine
    // encodes backspace as '\b' and Enter/Tab as control characters; map those
    // to Edit ops and send the remaining runs as CommitText.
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

__attribute__((visibility("default"))) void rf_set_config(void* h, int bitrateMbps, int fps, int codec, int chroma) {
    if (auto s = acquireSession(h)) {
        const uint8_t codecPref = codec < 0 ? remoteflash::kMediaCodecAuto : static_cast<uint8_t>(codec);
        const uint8_t chromaPref = chroma < 0 ? remoteflash::kMediaChromaAuto : static_cast<uint8_t>(chroma + 1);
        s->client.setSessionConfig(bitrateMbps > 0 ? static_cast<uint32_t>(bitrateMbps) : 0, fps > 0 ? fps : 0,
                                   codecPref, chromaPref);
        // The mobile clipboard menu performs only explicitly user-triggered
        // reads/writes, so it publishes the corresponding local allow bits.
        s->client.setClipboardSyncEnabled(true);
    }
}

__attribute__((visibility("default"))) int rf_fill_media_info(void* h, int64_t* out) {
    auto s = acquireSession(h);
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

__attribute__((visibility("default"))) void rf_send_file(void* h, const char* path) {
    if (auto s = acquireSession(h); s && path && *path)
        s->client.sendFile(path);
}

__attribute__((visibility("default"))) int rf_file_progress(void* h, int64_t* out) {
    auto s = acquireSession(h);
    if (!s || !out)
        return 0;
    out[0] = static_cast<int64_t>(s->client.fileBytesDone.load());
    out[1] = static_cast<int64_t>(s->client.fileBytesTotal.load());
    out[2] = static_cast<int64_t>(s->client.fileQueueCount.load());
    return 1;
}

__attribute__((visibility("default"))) int rf_file_fail_reason(void* h) {
    auto s = acquireSession(h);
    return s ? s->client.fileFailReason.load() : 0;
}

__attribute__((visibility("default"))) char* rf_current_file_name(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return nullptr;
    const std::string name = s->client.currentFileName();
    char* out = static_cast<char*>(std::malloc(name.size() + 1));
    if (out)
        std::memcpy(out, name.c_str(), name.size() + 1);
    return out;
}

// Both manual actions use the clipboard channel enabled by rf_set_config.
// The host publishes changes and has no request-current-clipboard message.
__attribute__((visibility("default"))) int rf_post_clipboard(void* h, const char* utf8) {
    auto s = acquireSession(h);
    if (!s || !utf8 || !*utf8)
        return 0;
    if (!s->client.stats.activated.load() || !(s->client.effectiveAllow() & remoteflash::kCapClipToHost))
        return 0;
    if (std::strlen(utf8) > remoteflash::kClipTextMaxBytes)
        return -1;
    s->client.postClipboardText(utf8);
    return 1;
}

__attribute__((visibility("default"))) char* rf_fetch_clipboard(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return nullptr;
    const auto update = s->client.fetchClipboardUpdate();
    if (!update)
        return nullptr;
    const std::string text =
        update->mode == static_cast<uint8_t>(remoteflash::ClipMode::Clear) ? std::string() : update->utf8;
    // The Avalonia Android head writes the returned text into the phone
    // clipboard; report Applied after handing it over (the platform write
    // itself is not observable here).
    s->client.reportClipboardResult(update->clock, remoteflash::ClipStatus::Applied);
    char* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out)
        std::memcpy(out, text.c_str(), text.size() + 1);
    return out;
}

__attribute__((visibility("default"))) void rf_free_string(char* p) {
    std::free(p);
}

// Stats snapshot, 22 int64 slots:
//   0 framesDecoded/s  1 framesRendered/s  2 bytes/s  3 rttUs
//   4 videoWidth  5 videoHeight  6 decodeTimeUs(sum)  7 decodedLatencyUs(sum)
//   8 packetsLost  9 lossEvents  10 backlogDrops  11 nacksSent
//   12 cursorX  13 cursorY  14 cursorVisible  15 cursorShape
//   16 connected (activated)  17 failReason (SessionFail)
//   18 pathKind  19 qualityScore  20 pathLossPermille  21 jitterUs
__attribute__((visibility("default"))) int rf_fill_stats(void* h, int64_t* out) {
    auto s = acquireSession(h);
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

__attribute__((visibility("default"))) int rf_cursor(void* h, int64_t* out) {
    auto s = acquireSession(h);
    if (!s || !out)
        return 0;
    auto& st = s->client.stats;
    out[0] = st.cursorX.load();
    out[1] = st.cursorY.load();
    out[2] = st.cursorVisible.load() ? 1 : 0;
    out[3] = st.cursorShape.load();
    return 1;
}

// The platform reports an interface/route change (Wi-Fi to cellular, VPN up,
// network lost). The session re-probes its paths and switches to the best
// surviving one instead of waiting out the heartbeat window.
__attribute__((visibility("default"))) void rf_network_changed(void* h) {
    if (auto s = acquireSession(h))
        s->client.notifyNetworkChanged();
}

// First direct connection: the session holds before SessionOpen until the user
// compares the fingerprint. Returns "target\nfingerprint" while a prompt is
// pending, or nullptr. Release with rf_free_string.
__attribute__((visibility("default"))) char* rf_host_key_prompt(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return nullptr;
    const auto prompt = s->client.hostKeyPrompt();
    if (!prompt)
        return nullptr;
    const std::string text = prompt->target + "\n" + prompt->fingerprint;
    char* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out)
        std::memcpy(out, text.c_str(), text.size() + 1);
    return out;
}

__attribute__((visibility("default"))) void rf_respond_host_key(void* h, int accept) {
    if (auto s = acquireSession(h))
        s->client.respondHostKey(accept != 0);
}

// Packed session state for cheap polling: low bit = connected, high byte =
// fail reason (SessionFail). 0 for a null handle.
__attribute__((visibility("default"))) int rf_state(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return 0;
    auto& st = s->client.stats;
    return (st.failReason.load() << 8) | (st.activated.load() ? 1 : 0);
}

// ConnectStage of the current attempt (see session/stream_client.h).
__attribute__((visibility("default"))) int rf_connect_stage(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return remoteflash::kConnectIdle;
    return s->client.stats.connectStage.load();
}

__attribute__((visibility("default"))) void rf_request_key_frame(void* h) {
    if (auto s = acquireSession(h))
        s->client.requestKeyFrame();
}

}  // extern "C"
