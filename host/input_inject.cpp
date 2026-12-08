#include "input_backend.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "remoteflash/protocol.h"
#include "utf8_conv.h"

using namespace remoteflash;

namespace {

// Tag written into dwExtraInfo of every injected input event. A client running
// on the same desktop as the host (loopback testing) receives the host's own
// injected clicks; without the tag the client would send them straight back and
// the two sides would ping-pong clicks forever. Avalonia leaves the extra info
// untouched, so the client can recognise and drop its own echo.
constexpr ULONG_PTR kInjectedInputTag = 0x52464C4D;  // 'RFLM'

}  // namespace

namespace input_backend {

bool available() {
    return true;
}

void flush() {}

int keyCodeFor(const HidScanMap& m) {
    return m.scan | (m.ext ? 0x100 : 0);
}

void moveAbsolute(uint16_t x, uint16_t y, const media::DisplayBounds& mon) {
    const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const LONG vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    const LONG mw = std::max<LONG>(0, mon.right - mon.left), mh = std::max<LONG>(0, mon.bottom - mon.top);
    const LONG px = mon.left + static_cast<LONG>(static_cast<int64_t>(x) * mw / 65535);
    const LONG py = mon.top + static_cast<LONG>(static_cast<int64_t>(y) * mh / 65535);
    // A one-pixel virtual screen makes (vw - 1) zero; keep the absolute
    // coordinate space non-degenerate instead of dividing by zero.
    const LONG ax = static_cast<LONG>((static_cast<int64_t>(px) - vx) * 65535 / std::max<LONG>(1, vw - 1));
    const LONG ay = static_cast<LONG>((static_cast<int64_t>(py) - vy) * 65535 / std::max<LONG>(1, vh - 1));
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dx = ax;
    in.mi.dy = ay;
    in.mi.dwExtraInfo = kInjectedInputTag;
    SendInput(1, &in, sizeof(in));
}

void sendMouseButton(uint8_t button, bool down) {
    static const DWORD downFlags[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                                      MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
    static const DWORD upFlags[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP,
                                    MOUSEEVENTF_XUP};
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = down ? downFlags[button] : upFlags[button];
    in.mi.mouseData = button >= 3 ? (button == 3 ? XBUTTON1 : XBUTTON2) : 0;
    in.mi.dwExtraInfo = kInjectedInputTag;
    SendInput(1, &in, sizeof(in));
    ++g_inpButtons;
}

void keyEvent(int code, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wScan = static_cast<WORD>(code & 0xff);
    in.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (code & 0x100)
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!down)
        in.ki.dwFlags |= KEYEVENTF_KEYUP;
    in.ki.dwExtraInfo = kInjectedInputTag;
    SendInput(1, &in, sizeof(in));
    ++g_inpKeys;
}

void typeUnicode(const std::string& utf8, bool) {
    const std::wstring wide = utf8ToWide(utf8);
    std::vector<INPUT> batch;
    batch.reserve(wide.size() * 2);
    for (const wchar_t ch : wide) {
        WORD vk = 0;
        if (ch == L'\b')
            vk = VK_BACK;
        else if (ch == L'\t')
            vk = VK_TAB;
        else if (ch == L'\r' || ch == L'\n')
            vk = VK_RETURN;
        for (int up = 0; up < 2; ++up) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            if (vk) {
                in.ki.wVk = vk;
                in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
                in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
            } else {
                in.ki.wScan = ch;
                in.ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
            }
            in.ki.dwExtraInfo = kInjectedInputTag;
            batch.push_back(in);
        }
        ++g_inpKeys;
    }
    if (!batch.empty())
        SendInput(static_cast<UINT>(batch.size()), batch.data(), sizeof(INPUT));
}

void editKey(uint8_t action) {
    WORD vk = VK_BACK;
    if (action == static_cast<uint8_t>(EditAction::Enter))
        vk = VK_RETURN;
    else if (action == static_cast<uint8_t>(EditAction::Tab))
        vk = VK_TAB;
    INPUT seq[2]{};
    for (int i = 0; i < 2; ++i) {
        seq[i].type = INPUT_KEYBOARD;
        seq[i].ki.wVk = vk;
        seq[i].ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        seq[i].ki.dwFlags = i ? KEYEVENTF_KEYUP : 0;
        seq[i].ki.dwExtraInfo = kInjectedInputTag;
    }
    SendInput(2, seq, sizeof(INPUT));
    ++g_inpKeys;
}

void wheel(int clicksX, int clicksY) {
    if (clicksY) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = static_cast<DWORD>(clicksY * WHEEL_DELTA);
        in.mi.dwExtraInfo = kInjectedInputTag;
        SendInput(1, &in, sizeof(in));
    }
    if (clicksX) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        in.mi.mouseData = static_cast<DWORD>(clicksX * WHEEL_DELTA);
        in.mi.dwExtraInfo = kInjectedInputTag;
        SendInput(1, &in, sizeof(in));
    }
}

}  // namespace input_backend
