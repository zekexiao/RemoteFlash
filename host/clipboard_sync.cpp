#include "clipboard_worker.h"

#include <windows.h>

#include <cstring>
#include <optional>

#include "shared_state.h"
#include "utf8_conv.h"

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

class WindowsClipboard {
public:
    bool write(const std::string& utf8) { return writeClipboardUtf8(utf8); }
    bool clear() { return clearClipboard(); }

    // The OS write moves the sequence number but isn't a local copy.
    void remoteHandled() { lastSeq_ = GetClipboardSequenceNumber(); }

    std::optional<std::string> pollLocalChange() {
        const DWORD seq = GetClipboardSequenceNumber();
        if (seq == lastSeq_)
            return std::nullopt;
        lastSeq_ = seq;
        return readClipboardUtf8();
    }

    void finishPoll() { Sleep(250); }

private:
    DWORD lastSeq_ = GetClipboardSequenceNumber();
};

}  // namespace

void clipboardThread(ClipboardState& clip) {
    WindowsClipboard board;
    runClipboardWorker(clip, board, g_shared.run, 16);
}
