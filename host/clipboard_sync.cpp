#include "clipboard_sync.h"

#include <windows.h>

#include <cstring>
#include <optional>

#include "utf8_conv.h"
#include "shared_state.h"
#include "remoteflash/session_state.h"

namespace {

std::optional<std::string> readClipboardUtf8() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (!h) {
            CloseClipboard();
            return std::string();  // no text on the clipboard right now
        }
        const auto* w = static_cast<const wchar_t*>(GlobalLock(h));
        std::string out = w ? wideToUtf8(w) : std::string();
        if (w)
            GlobalUnlock(h);
        CloseClipboard();
        return out;
    }
    return std::nullopt;  // clipboard stayed busy; skip this round
}

bool writeClipboardUtf8(const std::string& utf8) {
    const std::wstring w = utf8ToWide(utf8);
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        EmptyClipboard();
        const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!mem) {
            CloseClipboard();
            return false;
        }
        void* p = GlobalLock(mem);
        if (!p) {
            GlobalUnlock(mem);
            GlobalFree(mem);
            CloseClipboard();
            return false;
        }
        std::memcpy(p, w.c_str(), bytes);
        GlobalUnlock(mem);
        SetClipboardData(CF_UNICODETEXT, mem);  // ownership passes to the clipboard
        CloseClipboard();
        return true;
    }
    return false;
}

bool clearClipboard() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        EmptyClipboard();
        CloseClipboard();
        return true;
    }
    return false;
}

}  // namespace

void clipboardThread(ClipboardState& clip) {
    DWORD lastSeq = GetClipboardSequenceNumber();
    while (g_shared.run) {
        // Apply incoming remote versions first: the OS write moves the
        // sequence number, which must not look like a local copy.
        for (;;) {
            IncomingClip item;
            {
                std::lock_guard lk(clip.m);
                if (clip.incoming.empty())
                    break;
                item = std::move(clip.incoming.front());
                clip.incoming.pop_front();
            }
            uint8_t status = static_cast<uint8_t>(remoteflash::ClipStatus::Failed);
            if (item.mode == static_cast<uint8_t>(remoteflash::ClipMode::Text)) {
                if (writeClipboardUtf8(item.utf8))
                    status = static_cast<uint8_t>(remoteflash::ClipStatus::Applied);
            } else if (item.mode == static_cast<uint8_t>(remoteflash::ClipMode::Clear)) {
                if (clearClipboard())
                    status = static_cast<uint8_t>(remoteflash::ClipStatus::Applied);
            }
            lastSeq = GetClipboardSequenceNumber();
            std::lock_guard lk(clip.m);
            if (status == static_cast<uint8_t>(remoteflash::ClipStatus::Applied)) {
                clip.lastKnown =
                    item.mode == static_cast<uint8_t>(remoteflash::ClipMode::Text) ? item.utf8 : std::string();
                clip.appliedSessionId = item.sessionId;
                clip.appliedClock = item.clock;
                clip.appliedOrigin = remoteflash::ClipOrigin::Client;
                clip.appliedLocalGen = clip.localGen;
            }
            clip.results.push_back({item.sessionId, item.clock, status, item.mode, std::move(item.utf8)});
            while (clip.results.size() > 16)
                clip.results.pop_front();
        }

        const DWORD seq = GetClipboardSequenceNumber();
        if (seq != lastSeq) {
            lastSeq = seq;
            if (const auto text = readClipboardUtf8()) {
                std::lock_guard lk(clip.m);
                // Any real OS change invalidates a versioned paste target,
                // even when the text happens to be identical.
                ++clip.localGen;
                if (*text != clip.lastKnown) {
                    clip.lastKnown = *text;
                    LocalClip item;
                    item.mode = text->empty() ? static_cast<uint8_t>(remoteflash::ClipMode::Clear)
                                              : static_cast<uint8_t>(remoteflash::ClipMode::Text);
                    item.utf8 = *text;
                    clip.outgoing.push_back(std::move(item));
                    while (clip.outgoing.size() > 4)
                        clip.outgoing.pop_front();
                }
            }
        }
        Sleep(250);
    }
}
