#include "input_inject.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <vector>

#include "remoteflash/hid_keyboard.h"
#include "remoteflash/protocol.h"
#include "shared_state.h"
#include "utf8_conv.h"

using namespace remoteflash;

std::atomic<uint64_t> g_inpMoves{0}, g_inpButtons{0}, g_inpKeys{0};

namespace {

// Tag written into dwExtraInfo of every injected input event. A client running
// on the same desktop as the host (loopback testing) receives the host's own
// injected clicks; without the tag the client would send them straight back and
// the two sides would ping-pong clicks forever. Avalonia leaves the extra info
// untouched, so the client can recognise and drop its own echo.
constexpr ULONG_PTR kInjectedInputTag = 0x52464C4D;  // 'RFLM'

// Keys/buttons each session holds down. Released per session on authorization
// reset, focus loss, or teardown without interrupting keys another concurrent
// session still holds.
std::unordered_map<uint64_t, std::set<uint32_t>> g_heldKeys;  // scan | 0x100 for the E0-extended form
std::unordered_map<uint64_t, std::set<uint8_t>> g_heldButtons;
WORD g_wheelRemX = 0;
WORD g_wheelRemY = 0;

bool anySessionHoldsKey(uint32_t id) {
    for (const auto& [sid, keys] : g_heldKeys) {
        (void)sid;
        if (keys.contains(id))
            return true;
    }
    return false;
}

bool anySessionHoldsButton(uint8_t button) {
    for (const auto& [sid, buttons] : g_heldButtons) {
        (void)sid;
        if (buttons.contains(button))
            return true;
    }
    return false;
}

uint32_t keyId(const HidScanMap& m) {
    return static_cast<uint32_t>(m.scan) | (m.ext ? 0x100u : 0u);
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
    if (button > kInputMouseButtonMax)
        return;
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

void mouseButton(uint64_t sessionId, uint8_t button, bool down) {
    if (button > kInputMouseButtonMax)
        return;
    if (down) {
        auto& held = g_heldButtons[sessionId];
        const bool alreadyAny = anySessionHoldsButton(button);
        held.insert(button);
        if (!alreadyAny)
            sendMouseButton(button, true);
    } else {
        if (auto it = g_heldButtons.find(sessionId); it != g_heldButtons.end()) {
            it->second.erase(button);
            if (it->second.empty())
                g_heldButtons.erase(it);
        }
        if (!anySessionHoldsButton(button))
            sendMouseButton(button, false);
    }
}

void keyEvent(const HidScanMap& m, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wScan = m.scan;
    in.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (m.ext)
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!down)
        in.ki.dwFlags |= KEYEVENTF_KEYUP;
    in.ki.dwExtraInfo = kInjectedInputTag;
    SendInput(1, &in, sizeof(in));
    ++g_inpKeys;
}

void typeUnicode(const std::string& utf8) {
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

void wheel(int dx, int dy) {
    // Preserve fractional 120-unit remainders across events (§4).
    g_wheelRemX = static_cast<WORD>(static_cast<short>(g_wheelRemX) + dx);
    g_wheelRemY = static_cast<WORD>(static_cast<short>(g_wheelRemY) + dy);
    const int clicksY = static_cast<short>(g_wheelRemY) / WHEEL_DELTA;
    const int clicksX = static_cast<short>(g_wheelRemX) / WHEEL_DELTA;
    g_wheelRemY = static_cast<WORD>(static_cast<short>(g_wheelRemY) - clicksY * WHEEL_DELTA);
    g_wheelRemX = static_cast<WORD>(static_cast<short>(g_wheelRemX) - clicksX * WHEEL_DELTA);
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

}  // namespace

void injectPointerMove(uint16_t x, uint16_t y, const media::DisplayBounds& mon) {
    moveAbsolute(x, y, mon);
    ++g_inpMoves;
}

void injectInputOp(uint64_t sessionId, const InputOpMsg& op, const media::DisplayBounds& mon) {
    switch (op.kind) {
    case InputOpKind::Key: {
        if (op.page != kHidPageKeyboard)
            return;
        const auto mapped = hidUsageToScan(op.usage);
        if (!mapped)
            return;
        const uint32_t id = keyId(*mapped);
        if (op.down) {
            auto& held = g_heldKeys[sessionId];
            if (!held.insert(id).second)
                return;  // duplicate down adds no held state (host repeats itself)
            keyEvent(*mapped, true);
        } else {
            if (auto it = g_heldKeys.find(sessionId); it != g_heldKeys.end()) {
                it->second.erase(id);
                if (it->second.empty())
                    g_heldKeys.erase(it);
            }
            if (!anySessionHoldsKey(id))
                keyEvent(*mapped, false);
        }
        return;
    }
    case InputOpKind::CommitText:
        typeUnicode(std::string(reinterpret_cast<const char*>(op.text.data()), op.text.size()));
        return;
    case InputOpKind::Edit: editKey(op.action); return;
    case InputOpKind::Button:
        moveAbsolute(op.x, op.y, mon);
        g_inpMoves++;
        mouseButton(sessionId, op.button, op.down != 0);
        return;
    case InputOpKind::Wheel:
        moveAbsolute(op.x, op.y, mon);
        g_inpMoves++;
        wheel(op.dx, op.dy);
        return;
    case InputOpKind::ReleaseAll: injectReleaseAllHeld(sessionId); return;
    case InputOpKind::Paste: injectPasteShortcut(); return;
    }
}

void injectReleaseAllHeld(uint64_t sessionId) {
    if (auto it = g_heldKeys.find(sessionId); it != g_heldKeys.end()) {
        std::set<uint32_t> keys = std::move(it->second);
        g_heldKeys.erase(it);
        for (const uint32_t id : keys) {
            if (!anySessionHoldsKey(id)) {
                HidScanMap m{0, static_cast<uint8_t>(id & 0xff), static_cast<uint8_t>((id & 0x100) ? 0xE0 : 0)};
                keyEvent(m, false);
            }
        }
    }
    if (auto it = g_heldButtons.find(sessionId); it != g_heldButtons.end()) {
        std::set<uint8_t> buttons = std::move(it->second);
        g_heldButtons.erase(it);
        for (const uint8_t b : buttons) {
            if (!anySessionHoldsButton(b))
                sendMouseButton(b, false);
        }
    }
    if (g_heldKeys.empty() && g_heldButtons.empty())
        g_wheelRemX = g_wheelRemY = 0;
}

void injectPasteShortcut() {
    static const HidScanMap ctrl{0xE0, 0x1D, 0};
    static const HidScanMap v{0x19, 0x2F, 0};
    // Synthesize only the transitions no user is already holding. An
    // unconditional Ctrl-up would release a Ctrl a user still has down and
    // leave g_heldKeys tracking it as held, so the real key-up would be a
    // duplicate release and the next injected Ctrl would think it is held.
    const bool ctrlHeld = anySessionHoldsKey(keyId(ctrl));
    const bool vHeld = anySessionHoldsKey(keyId(v));
    if (!ctrlHeld)
        keyEvent(ctrl, true);
    if (!vHeld) {
        keyEvent(v, true);
        keyEvent(v, false);
    }
    if (!ctrlHeld)
        keyEvent(ctrl, false);
}
