#include "input_inject.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <set>
#include <string>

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

std::set<KeyCode> g_heldKeys;
std::set<uint8_t> g_heldButtons;
int g_wheelRemX = 0;
int g_wheelRemY = 0;
constexpr int kWheelDelta = 120;

// PC scan set 1 (+E0) -> Linux evdev code. Plain set-1 codes equal evdev for
// the main block; the E0 forms live elsewhere in input-event-codes.h.
int scanToEvdev(const HidScanMap& m) {
    if (!m.ext)
        return m.scan;
    switch (m.scan) {
    case 0x1C: return 96;   // KEY_KPENTER
    case 0x1D: return 97;   // KEY_RIGHTCTRL
    case 0x35: return 98;   // KEY_KPSLASH
    case 0x37: return 99;   // KEY_SYSRQ
    case 0x38: return 100;  // KEY_RIGHTALT
    case 0x47: return 102;  // KEY_HOME
    case 0x48: return 103;  // KEY_UP
    case 0x49: return 104;  // KEY_PAGEUP
    case 0x4B: return 105;  // KEY_LEFT
    case 0x4D: return 106;  // KEY_RIGHT
    case 0x4F: return 107;  // KEY_END
    case 0x50: return 108;  // KEY_DOWN
    case 0x51: return 109;  // KEY_PAGEDOWN
    case 0x52: return 110;  // KEY_INSERT
    case 0x53: return 111;  // KEY_DELETE
    case 0x5B: return 125;  // KEY_LEFTMETA
    case 0x5C: return 126;  // KEY_RIGHTMETA
    case 0x5D: return 127;  // KEY_COMPOSE
    }
    return 0;
}

KeyCode keyCodeFor(const HidScanMap& m) {
    const int evdev = scanToEvdev(m);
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

void mouseButton(uint8_t button, bool down) {
    if (button > kInputMouseButtonMax || !x().usable)
        return;
    // left, right, middle, back (X1), forward (X2)
    static const unsigned xButtons[] = {1, 3, 2, 8, 9};
    rawButton(xButtons[button], down);
    flush();
    if (down)
        g_heldButtons.insert(button);
    else
        g_heldButtons.erase(button);
    ++g_inpButtons;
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
        if (XkbKeycodeToKeysym(d, code, 0, 0) == sym) {
            XTestFakeKeyEvent(d, code, True, CurrentTime);
            XTestFakeKeyEvent(d, code, False, CurrentTime);
            return;
        }
        if (XkbKeycodeToKeysym(d, code, 0, 1) == sym) {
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

void wheel(int dx, int dy) {
    if (!x().usable)
        return;
    // Keep fractional 120-unit remainders across events (§4). Positive dy
    // scrolls away from the user (X button 4), positive dx to the right (7).
    g_wheelRemX += dx;
    g_wheelRemY += dy;
    const int clicksY = g_wheelRemY / kWheelDelta;
    const int clicksX = g_wheelRemX / kWheelDelta;
    g_wheelRemY -= clicksY * kWheelDelta;
    g_wheelRemX -= clicksX * kWheelDelta;
    wheelClicks(clicksY, 4, 5);
    wheelClicks(clicksX, 7, 6);
    flush();
}

}  // namespace

void injectPointerMove(uint16_t px, uint16_t py, const media::DisplayBounds& mon) {
    moveAbsolute(px, py, mon);
    ++g_inpMoves;
}

void injectInputOp(const InputOpMsg& op, const media::DisplayBounds& mon) {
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
            if (!g_heldKeys.insert(code).second)
                return;  // duplicate down adds no held state (host repeats itself)
        } else {
            g_heldKeys.erase(code);
        }
        keyCodeEvent(code, op.down != 0);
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
        mouseButton(op.button, op.down != 0);
        return;
    case InputOpKind::Wheel:
        moveAbsolute(op.x, op.y, mon);
        g_inpMoves++;
        wheel(op.dx, op.dy);
        return;
    case InputOpKind::ReleaseAll: injectReleaseAllHeld(); return;
    case InputOpKind::Paste: injectPasteShortcut(); return;
    }
}

void injectReleaseAllHeld() {
    for (const KeyCode code : g_heldKeys)
        keyCodeEvent(code, false);
    g_heldKeys.clear();
    for (const uint8_t b : std::set<uint8_t>(g_heldButtons))
        mouseButton(b, false);
    g_heldButtons.clear();
    g_wheelRemX = g_wheelRemY = 0;
    if (x().usable)
        flush();
}

void injectPasteShortcut() {
    static const HidScanMap ctrl{0xE0, 0x1D, 0};
    static const HidScanMap v{0x19, 0x2F, 0};
    const KeyCode ctrlCode = keyCodeFor(ctrl);
    const KeyCode vCode = keyCodeFor(v);
    // Synthesize only the transitions the user is not already holding, so the
    // held-key bookkeeping stays exact (see the Windows injector).
    const bool ctrlHeld = g_heldKeys.contains(ctrlCode);
    const bool vHeld = g_heldKeys.contains(vCode);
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
