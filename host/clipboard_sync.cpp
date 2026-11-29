#include "clipboard_sync.h"

#include "utf8_conv.h"

#include <windows.h>

#include <optional>

#include "shared_state.h"
#include "remoteflash/protocol.h"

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

void writeClipboardUtf8(const std::string& utf8) {
    const std::wstring w = utf8ToWide(utf8);
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        EmptyClipboard();
        const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void* p = GlobalLock(mem);
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);  // ownership passes to the clipboard
        }
        CloseClipboard();
        return;
    }
}

// Incoming file transfer state. Files land in a fixed directory under the
// user's Downloads folder; names are sanitized to a bare filename and
// deduplicated. Chunks arrive as independent reliable messages in any order

}  // namespace

void clipboardThread(ClipboardState& clip) {
    DWORD lastSeq = 0;
    while (g_shared.run) {
        // Apply incoming remote texts first, so the echo they cause is
        // suppressed by lastKnown when the sequence number moves.
        {
            std::lock_guard lk(clip.m);
            while (!clip.incoming.empty()) {
                const std::string text = std::move(clip.incoming.front());
                clip.incoming.pop_front();
                if (!g_shared.clipEnabled.load())
                    continue;
                clip.lastKnown = text;
                writeClipboardUtf8(text);
            }
        }
        const DWORD seq = GetClipboardSequenceNumber();
        if (seq != lastSeq) {
            lastSeq = seq;
            if (const auto text = readClipboardUtf8()) {
                std::lock_guard lk(clip.m);
                if (!g_shared.clipEnabled.load()) {
                    clip.lastKnown = *text;  // track silently: no sync, but no backlog when re-enabled
                } else if (*text != clip.lastKnown && !text->empty() && text->size() <= remoteflash::kClipboardMaxBytes) {
                    clip.lastKnown = *text;
                    clip.outgoing.push_back(*text);
                    while (clip.outgoing.size() > 4)
                        clip.outgoing.pop_front();
                } else {
                    clip.lastKnown = *text;  // still track it, or every unrelated change re-triggers
                }
            }
        }
        Sleep(400);
    }
}

