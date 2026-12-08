#include "input_inject.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>

#include "remoteflash/hid_keyboard.h"
#include "remoteflash/log.h"
#include "remoteflash/protocol.h"
#include "x11_display.h"

using namespace remoteflash;

std::atomic<uint64_t> g_inpMoves{0}, g_inpButtons{0}, g_inpKeys{0};

namespace {

// XTest injection on the network thread's own X connection. Keys are sent as
// physical keycodes (evdev code + 8, the layout every current Xorg/Xvfb uses),
// so the host's keyboard layout decides the produced character exactly like
// it does for a local keyboard.
struct XInput {
    x11::DisplayConnection dpy;
    bool usable = false;
    KeyCode scratch = 0;  // unmapped keycode borrowed to type arbitrary Unicode

    XInput() {
        if (!dpy) {
            remoteflash::log::error("input: cannot open X display\n");
            return;
        }
        int ev = 0, err = 0, major = 0, minor = 0;
        if (!XTestQueryExtension(dpy.get(), &ev, &err, &major, &minor)) {
            remoteflash::log::error("input: the X server has no XTEST extension\n");
            return;
        }
        usable = true;
        int minCode = 0, maxCode = 0;
        XDisplayKeycodes(dpy.get(), &minCode, &maxCode);
        int perCode = 0;
        KeySym* syms = XGetKeyboardMapping(dpy.get(), static_cast<KeyCode>(minCode), maxCode - minCode + 1, &perCode);
        if (syms) {
            for (int code = maxCode; code >= minCode && !scratch; --code) {
                bool empty = true;
                for (int i = 0; i < perCode; ++i)
                    empty &= syms[(code - minCode) * perCode + i] == NoSymbol;
                if (empty)
                    scratch = static_cast<KeyCode>(code);
            }
            XFree(syms);
        }
    }
};

XInput& x() {
    static XInput input;
    return input;
}

std::unordered_map<uint64_t, std::set<KeyCode>> g_heldKeys;
std::unordered_map<uint64_t, std::set<uint8_t>> g_heldButtons;
struct WheelRem {
    int x = 0;
    int y = 0;
};
std::unordered_map<uint64_t, WheelRem> g_wheelRem;
constexpr int kWheelDelta = 120;

bool anySessionHoldsKey(KeyCode code) {
    for (const auto& [sid, keys] : g_heldKeys) {
        (void)sid;
        if (keys.contains(code))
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

KeyCode keyCodeFor(const HidScanMap& m) {
    const int evdev = hidScanToEvdev(m.scan, m.ext != 0);
    return evdev > 0 ? static_cast<KeyCode>(evdev + 8) : 0;
}

void flush() {
    XFlush(x().dpy.get());
}

void moveAbsolute(uint16_t px, uint16_t py, const media::DisplayBounds& mon) {
    if (!x().usable)
        return;
    const int mw = std::max(0, mon.right - mon.left - 1), mh = std::max(0, mon.bottom - mon.top - 1);
    const int ax = mon.left + static_cast<int>(static_cast<int64_t>(px) * mw / 65535);
    const int ay = mon.top + static_cast<int>(static_cast<int64_t>(py) * mh / 65535);
    // Screen -1 means "the screen the pointer is on"; root coordinates span
    // every monitor of the X screen.
    XTestFakeMotionEvent(x().dpy.get(), -1, ax, ay, CurrentTime);
    flush();
}

void rawButton(unsigned xButton, bool down) {
    XTestFakeButtonEvent(x().dpy.get(), xButton, down ? True : False, CurrentTime);
}

void sendMouseButton(uint8_t button, bool down) {
    if (button > kInputMouseButtonMax || !x().usable)
        return;
    // left, right, middle, back (X1), forward (X2)
    static const unsigned xButtons[] = {1, 3, 2, 8, 9};
    rawButton(xButtons[button], down);
    flush();
    ++g_inpButtons;
}

void mouseButton(uint64_t sessionId, uint8_t button, bool down) {
    if (button > kInputMouseButtonMax || !x().usable)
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

void keyCodeEvent(KeyCode code, bool down) {
    if (!code || !x().usable)
        return;
    XTestFakeKeyEvent(x().dpy.get(), code, down ? True : False, CurrentTime);
    ++g_inpKeys;
}

void tapKeySym(KeySym sym) {
    Display* d = x().dpy.get();
    if (const KeyCode code = XKeysymToKeycode(d, sym)) {
        XTestFakeKeyEvent(d, code, True, CurrentTime);
        XTestFakeKeyEvent(d, code, False, CurrentTime);
    }
}

// Types one Unicode scalar. Characters reachable on the current layout use
// their own key (with Shift for level 2); anything else is bound to the spare
// keycode for the duration of the tap, the same technique xdotool uses.
void typeCodepoint(uint32_t cp) {
    Display* d = x().dpy.get();
    if (cp == '\b') {
        tapKeySym(XK_BackSpace);
        return;
    }
    if (cp == '\t') {
        tapKeySym(XK_Tab);
        return;
    }
    if (cp == '\r' || cp == '\n') {
        tapKeySym(XK_Return);
        return;
    }
    if (cp < 0x20 || cp == 0x7F)
        return;
    const KeySym sym = (cp < 0x100) ? static_cast<KeySym>(cp) : static_cast<KeySym>(0x01000000u | cp);
    const KeyCode code = XKeysymToKeycode(d, sym);
    const bool heldModifier = !g_heldKeys.empty();
    if (code && !heldModifier) {
        const KeySym level0 = XkbKeycodeToKeysym(d, code, 0, 0);
        const KeySym level1 = XkbKeycodeToKeysym(d, code, 0, 1);
        // Caps Lock swaps the levels of a lower/upper case pair.
        KeySym lower = 0, upper = 0;
        XConvertCase(level0, &lower, &upper);
        XkbStateRec state{};
        const bool capsSwap = lower != upper && level0 == lower && level1 == upper &&
                              XkbGetState(d, XkbUseCoreKbd, &state) == Success && (state.locked_mods & LockMask);
        const KeySym plain = capsSwap ? level1 : level0;
        const KeySym shifted = capsSwap ? level0 : level1;
        if (plain == sym) {
            XTestFakeKeyEvent(d, code, True, CurrentTime);
            XTestFakeKeyEvent(d, code, False, CurrentTime);
            return;
        }
        if (shifted == sym) {
            const KeyCode shift = XKeysymToKeycode(d, XK_Shift_L);
            XTestFakeKeyEvent(d, shift, True, CurrentTime);
            XTestFakeKeyEvent(d, code, True, CurrentTime);
            XTestFakeKeyEvent(d, code, False, CurrentTime);
            XTestFakeKeyEvent(d, shift, False, CurrentTime);
            return;
        }
    }
    const KeyCode scratch = x().scratch;
    if (!scratch)
        return;
    KeySym pair[2] = {sym, sym};
    XChangeKeyboardMapping(d, scratch, 2, pair, 1);
    XSync(d, False);
    XTestFakeKeyEvent(d, scratch, True, CurrentTime);
    XTestFakeKeyEvent(d, scratch, False, CurrentTime);
    XSync(d, False);
    KeySym none[2] = {NoSymbol, NoSymbol};
    XChangeKeyboardMapping(d, scratch, 2, none, 1);
}

void typeUnicode(const std::string& utf8) {
    if (!x().usable)
        return;
    const auto* s = reinterpret_cast<const unsigned char*>(utf8.data());
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;) {
        uint32_t cp = s[i];
        int len = 1;
        if (cp >= 0xF0 && i + 3 < n) {
            cp = ((cp & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            len = 4;
        } else if (cp >= 0xE0 && i + 2 < n) {
            cp = ((cp & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            len = 3;
        } else if (cp >= 0xC0 && i + 1 < n) {
            cp = ((cp & 0x1F) << 6) | (s[i + 1] & 0x3F);
            len = 2;
        } else if (cp >= 0x80) {
            cp = 0xFFFD;
        }
        i += static_cast<size_t>(len);
        typeCodepoint(cp);
        ++g_inpKeys;
    }
    flush();
}

void editKey(uint8_t action) {
    if (!x().usable)
        return;
    KeySym sym = XK_BackSpace;
    if (action == static_cast<uint8_t>(EditAction::Enter))
        sym = XK_Return;
    else if (action == static_cast<uint8_t>(EditAction::Tab))
        sym = XK_Tab;
    tapKeySym(sym);
    flush();
    ++g_inpKeys;
}

void wheelClicks(int clicks, unsigned positiveButton, unsigned negativeButton) {
    const unsigned b = clicks > 0 ? positiveButton : negativeButton;
    for (int i = 0; i < std::abs(clicks); ++i) {
        rawButton(b, true);
        rawButton(b, false);
    }
}

void wheel(uint64_t sessionId, int dx, int dy) {
    if (!x().usable)
        return;
    // Keep fractional 120-unit remainders per session across events (§4).
    // Positive dy scrolls away from the user (X button 4), positive dx to the right (7).
    WheelRem& rem = g_wheelRem[sessionId];
    rem.x += dx;
    rem.y += dy;
    const int clicksY = rem.y / kWheelDelta;
    const int clicksX = rem.x / kWheelDelta;
    rem.y -= clicksY * kWheelDelta;
    rem.x -= clicksX * kWheelDelta;
    if (rem.x == 0 && rem.y == 0)
        g_wheelRem.erase(sessionId);
    wheelClicks(clicksY, 4, 5);
    wheelClicks(clicksX, 7, 6);
    flush();
}

}  // namespace

void injectPointerMove(uint16_t px, uint16_t py, const media::DisplayBounds& mon) {
    moveAbsolute(px, py, mon);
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
        const KeyCode code = keyCodeFor(*mapped);
        if (!code)
            return;
        if (op.down) {
            auto& held = g_heldKeys[sessionId];
            if (!held.insert(code).second)
                return;  // duplicate down adds no held state (host repeats itself)
            keyCodeEvent(code, true);
        } else {
            if (auto it = g_heldKeys.find(sessionId); it != g_heldKeys.end()) {
                it->second.erase(code);
                if (it->second.empty())
                    g_heldKeys.erase(it);
            }
            if (!anySessionHoldsKey(code))
                keyCodeEvent(code, false);
        }
        flush();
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
        wheel(sessionId, op.dx, op.dy);
        return;
    case InputOpKind::ReleaseAll: injectReleaseAllHeld(sessionId); return;
    case InputOpKind::Paste: injectPasteShortcut(); return;
    }
}

void injectReleaseAllHeld(uint64_t sessionId) {
    if (auto it = g_heldKeys.find(sessionId); it != g_heldKeys.end()) {
        std::set<KeyCode> keys = std::move(it->second);
        g_heldKeys.erase(it);
        for (const KeyCode code : keys) {
            if (!anySessionHoldsKey(code))
                keyCodeEvent(code, false);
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
    g_wheelRem.erase(sessionId);
    if (x().usable)
        flush();
}

void injectPasteShortcut() {
    static const HidScanMap ctrl{0xE0, 0x1D, 0};
    static const HidScanMap v{0x19, 0x2F, 0};
    const KeyCode ctrlCode = keyCodeFor(ctrl);
    const KeyCode vCode = keyCodeFor(v);
    // Synthesize only the transitions no user is already holding, so the
    // held-key bookkeeping stays exact (see the Windows injector).
    const bool ctrlHeld = anySessionHoldsKey(ctrlCode);
    const bool vHeld = anySessionHoldsKey(vCode);
    if (!ctrlHeld)
        keyCodeEvent(ctrlCode, true);
    if (!vHeld) {
        keyCodeEvent(vCode, true);
        keyCodeEvent(vCode, false);
    }
    if (!ctrlHeld)
        keyCodeEvent(ctrlCode, false);
    if (x().usable)
        flush();
}
