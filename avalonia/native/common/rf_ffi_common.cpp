// Desktop (Windows, Linux) implementation of the rf_* calls that only talk to
// the session client: input, clipboard, files, stats and host-key prompts.
// Handle lifetime, start/stop and the video pipeline live in the platform
// files. Mirrors the Android binding in avalonia/native/android/rf_ffi.cpp.

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "remoteflash/hid_keyboard.h"
#include "remoteflash/protocol.h"
#include "remoteflash/rf_ffi.h"
#include "rf_ffi_session.h"
#include "stream_client.h"

namespace {

char* copyString(const std::string& text) {
    char* out = static_cast<char*>(std::malloc(text.size() + 1));
    if (out)
        std::memcpy(out, text.c_str(), text.size() + 1);
    return out;
}

}  // namespace

extern "C" {

RF_API void rf_set_state_dir(void* h, const char* dir) {
    if (auto* c = rfClient(h); c && dir)
        c->setStateDir(dir);
}

RF_API void rf_set_account_ticket(void* h, const void* account_ticket, int account_ticket_len) {
    auto* c = rfClient(h);
    if (!c || !account_ticket || account_ticket_len <= 0)
        return;
    const auto* bytes = static_cast<const uint8_t*>(account_ticket);
    c->setAccountTicket(std::vector<uint8_t>(bytes, bytes + account_ticket_len));
}

RF_API void rf_mouse_move(void* h, double x, double y) {
    if (auto* c = rfClient(h))
        c->postMouseMove(static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_mouse_button(void* h, int button, int down, double x, double y) {
    if (auto* c = rfClient(h))
        c->postMouseButton(button, down != 0, static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_wheel(void* h, int dx, int dy, double x, double y) {
    if (auto* c = rfClient(h))
        c->postWheel(dx, dy, static_cast<float>(x), static_cast<float>(y));
}

RF_API void rf_key_hid(void* h, int page, int usage, int down) {
    if (auto* c = rfClient(h))
        c->postKey(static_cast<uint16_t>(page), static_cast<uint16_t>(usage), down != 0);
}

RF_API void rf_key(void* h, int scan, int down) {
    auto* c = rfClient(h);
    if (!c)
        return;
    const uint8_t code = static_cast<uint8_t>(scan & 0xFF);
    const bool extended = (scan & 0xFF00) == 0xE000;
    const auto usage = remoteflash::hidScanToUsage(code, extended);
    if (usage)
        c->postKey(remoteflash::kHidPageKeyboard, *usage, down != 0);
}

RF_API void rf_release_all(void* h) {
    if (auto* c = rfClient(h))
        c->postReleaseAll();
}

RF_API void rf_post_text(void* h, const char* utf8) {
    auto* c = rfClient(h);
    if (!c || !utf8)
        return;
    // v3 separates committed text from structural edits; keep the same
    // control-character mapping as the Android binding.
    std::string run;
    auto flush = [&] {
        if (!run.empty()) {
            c->postCommitText(std::move(run));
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
            c->postEdit(action);
        } else {
            run.push_back(ch);
        }
    }
    flush();
}

RF_API void rf_set_config(void* h, int bitrate_mbps, int fps, int codec, int chroma) {
    if (auto* c = rfClient(h)) {
        const uint8_t codecPref = codec < 0 ? remoteflash::kMediaCodecAuto : static_cast<uint8_t>(codec);
        const uint8_t chromaPref = chroma < 0 ? remoteflash::kMediaChromaAuto : static_cast<uint8_t>(chroma + 1);
        c->setSessionConfig(bitrate_mbps > 0 ? static_cast<uint32_t>(bitrate_mbps) : 0, fps > 0 ? fps : 0, codecPref,
                            chromaPref);
        c->setClipboardSyncEnabled(true);
    }
}

RF_API int rf_fill_media_info(void* h, int64_t* out) {
    auto* c = rfClient(h);
    if (!c || !out)
        return 0;
    const auto info = c->mediaInfo();
    if (!info)
        return 0;
    out[0] = info->codecCaps;
    out[1] = info->chromaCaps;
    out[2] = info->maxFps;
    out[3] = info->maxBitrateMbps;
    return 1;
}

RF_API void rf_send_file(void* h, const char* path) {
    if (auto* c = rfClient(h); c && path && *path)
        c->sendFile(path);
}

RF_API int rf_file_progress(void* h, int64_t* out) {
    auto* c = rfClient(h);
    if (!c || !out)
        return 0;
    out[0] = static_cast<int64_t>(c->fileBytesDone.load());
    out[1] = static_cast<int64_t>(c->fileBytesTotal.load());
    out[2] = static_cast<int64_t>(c->fileQueueCount.load());
    return 1;
}

RF_API int rf_file_fail_reason(void* h) {
    auto* c = rfClient(h);
    return c ? c->fileFailReason.load() : 0;
}

RF_API char* rf_current_file_name(void* h) {
    auto* c = rfClient(h);
    if (!c)
        return nullptr;
    return copyString(c->currentFileName());
}

RF_API int rf_post_clipboard(void* h, const char* utf8) {
    auto* c = rfClient(h);
    if (!c || !utf8 || !*utf8)
        return 0;
    if (!c->stats.activated.load() || !(c->effectiveAllow() & remoteflash::kCapClipToHost))
        return 0;
    if (std::strlen(utf8) > remoteflash::kClipTextMaxBytes)
        return -1;
    c->postClipboardText(utf8);
    return 1;
}

RF_API char* rf_fetch_clipboard(void* h) {
    auto* c = rfClient(h);
    if (!c)
        return nullptr;
    const auto update = c->fetchClipboardUpdate();
    if (!update)
        return nullptr;
    const std::string text =
        update->mode == static_cast<uint8_t>(remoteflash::ClipMode::Clear) ? std::string() : update->utf8;
    c->reportClipboardResult(update->clock, remoteflash::ClipStatus::Applied);
    return copyString(text);
}

RF_API void rf_free_string(char* p) {
    std::free(p);
}

RF_API int rf_fill_stats(void* h, int64_t* out) {
    auto* c = rfClient(h);
    if (!c || !out)
        return 0;
    auto& st = c->stats;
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
    auto* c = rfClient(h);
    if (!c || !out)
        return 0;
    auto& st = c->stats;
    out[0] = st.cursorX.load();
    out[1] = st.cursorY.load();
    out[2] = st.cursorVisible.load() ? 1 : 0;
    out[3] = st.cursorShape.load();
    return 1;
}

RF_API int rf_state(void* h) {
    auto* c = rfClient(h);
    if (!c)
        return 0;
    auto& st = c->stats;
    return (st.failReason.load() << 8) | (st.activated.load() ? 1 : 0);
}

RF_API int rf_connect_stage(void* h) {
    auto* c = rfClient(h);
    if (!c)
        return remoteflash::kConnectIdle;
    return c->stats.connectStage.load();
}

RF_API void rf_request_key_frame(void* h) {
    if (auto* c = rfClient(h))
        c->requestKeyFrame();
}

RF_API void rf_network_changed(void* h) {
    if (auto* c = rfClient(h))
        c->notifyNetworkChanged();
}

RF_API char* rf_host_key_prompt(void* h) {
    auto* c = rfClient(h);
    if (!c)
        return nullptr;
    const auto prompt = c->hostKeyPrompt();
    if (!prompt)
        return nullptr;
    return copyString(prompt->target + "\n" + prompt->fingerprint);
}

RF_API void rf_respond_host_key(void* h, int accept) {
    if (auto* c = rfClient(h))
        c->respondHostKey(accept != 0);
}

}  // extern "C"
