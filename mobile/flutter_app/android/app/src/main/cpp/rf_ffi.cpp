// C ABI for dart:ffi - everything the Flutter UI drives except surface
// passing (which must cross JNI because a Surface jobject cannot travel
// through ffi).
//
// Memory rule: strings returned by rf_* are malloc'ed; Dart must release
// them with rf_free_string.

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "session_holder.h"
#include <memory>
#include <unordered_map>

namespace {
std::mutex sessionsMutex;
uintptr_t nextHandle = 1;
std::unordered_map<void*, std::shared_ptr<SessionHolder>> sessions;
}

std::shared_ptr<SessionHolder> acquireSession(void* handle) {
    std::lock_guard lock(sessionsMutex);
    const auto found = sessions.find(handle);
    return found == sessions.end() ? nullptr : found->second;
}

extern "C" {

__attribute__((visibility("default"))) void* rf_create() {
    std::lock_guard lock(sessionsMutex);
    void* handle = reinterpret_cast<void*>(nextHandle++);
    sessions.emplace(handle, std::shared_ptr<SessionHolder>(new SessionHolder(), [](SessionHolder* session) {
        session->shutdown();
        delete session;
    }));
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
                                                    const char* relay, const char* id, int forceRelay,
                                                    int codecCaps) {
    auto s = acquireSession(h);
    if (!s)
        return 0;
    if (codecCaps != 0)
        s->client.setCodecCaps(static_cast<uint8_t>(codecCaps));
    const bool ok = s->client.start(host ? host : "", static_cast<uint16_t>(port), password ? password : "",
                                    relay ? relay : "", id ? id : "", forceRelay != 0);
    if (ok)
        s->startDecode();
    return ok ? 1 : 0;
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

__attribute__((visibility("default"))) void rf_wheel(void* h, int deltaY) {
    if (auto s = acquireSession(h))
        s->client.postWheel(deltaY);
}

__attribute__((visibility("default"))) void rf_key(void* h, int scan, int down) {
    if (auto s = acquireSession(h))
        s->client.postKey(scan, down != 0);
}

__attribute__((visibility("default"))) void rf_post_text(void* h, const char* utf8) {
    if (auto s = acquireSession(h); s && utf8)
        s->client.postText(utf8);
}

__attribute__((visibility("default"))) void rf_set_config(void* h, int bitrateMbps, int fps) {
    if (auto s = acquireSession(h))
        s->client.setSessionConfig(static_cast<uint32_t>(bitrateMbps), fps, true);
}

// Both manual actions use the clipboard channel enabled by rf_set_config.
// The host publishes changes and has no request-current-clipboard message.
__attribute__((visibility("default"))) int rf_post_clipboard(void* h, const char* utf8) {
    auto s = acquireSession(h);
    if (!s || s->client.stats.rttUs.load() < 0 || !utf8 || !*utf8)
        return 0;
    if (std::strlen(utf8) > remoteflash::kClipboardMaxBytes)
        return -1;
    s->client.postClipboardText(utf8);
    return 1;
}

__attribute__((visibility("default"))) char* rf_fetch_clipboard(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return nullptr;
    const auto text = s->client.fetchClipboardText();
    if (!text)
        return nullptr;
    char* out = static_cast<char*>(std::malloc(text->size() + 1));
    if (out)
        std::memcpy(out, text->c_str(), text->size() + 1);
    return out;
}

__attribute__((visibility("default"))) void rf_free_string(char* p) {
    std::free(p);
}

// Stats snapshot, same layout as the JNI fillStats:
//   0 framesDecoded/s  1 framesRendered/s  2 bytes/s  3 rttUs
//   4 videoWidth  5 videoHeight  6 decodeTimeUs(sum)  7 decodedLatencyUs(sum)
//   8 packetsLost  9 lossEvents  10 backlogDrops  11 nacksSent
//   12 cursorX  13 cursorY  14 cursorVisible  15 cursorShape
//   16 connected (rttUs >= 0)  17 failReason (SessionFail)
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
    out[16] = st.rttUs.load() >= 0 ? 1 : 0;
    out[17] = st.failReason.load();
    return 1;
}

// Packed session state for cheap polling: low bit = connected, high byte =
// fail reason (SessionFail). 0 for a null handle.
__attribute__((visibility("default"))) int rf_state(void* h) {
    auto s = acquireSession(h);
    if (!s)
        return 0;
    auto& st = s->client.stats;
    return (st.failReason.load() << 8) | (st.rttUs.load() >= 0 ? 1 : 0);
}

__attribute__((visibility("default"))) void rf_request_key_frame(void* h) {
    if (auto s = acquireSession(h))
        s->client.requestKeyFrame();
}

}  // extern "C"
