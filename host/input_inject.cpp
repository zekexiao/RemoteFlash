#include <vector>
#include "input_inject.h"

#include <atomic>
#include <cstdint>

#include "shared_state.h"

using namespace remoteflash;

std::atomic<uint64_t> g_inpMoves{0}, g_inpButtons{0}, g_inpKeys{0};

void injectUnicodeText(const wchar_t* text, size_t len) {
    std::vector<INPUT> batch;
    batch.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        WORD vk = 0;
        if (text[i] == L'\b')
            vk = VK_BACK;
        else if (text[i] == L'\t')
            vk = VK_TAB;
        else if (text[i] == L'\r' || text[i] == L'\n')
            vk = VK_RETURN;
        if (text[i] == L'\n' && i > 0 && text[i - 1] == L'\r')
            continue;  // CRLF is one Enter
        for (int up = 0; up < 2; ++up) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            if (vk) {
                in.ki.wVk = vk;
                in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
                in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
            } else {
                in.ki.wScan = text[i];
                in.ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
            }
            batch.push_back(in);
        }
        g_inpKeys += 1;
    }
    if (!batch.empty())
        SendInput(static_cast<UINT>(batch.size()), batch.data(), sizeof(INPUT));
}

void injectInput(const InputEvent& e, const RECT& mon) {
    INPUT in{};
    switch (e.type) {
    case InputType::MouseMove:
    case InputType::MouseButton: {
        const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const LONG vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const LONG mw = mon.right - mon.left, mh = mon.bottom - mon.top;
        const LONG px = mon.left + static_cast<LONG>(static_cast<int64_t>(e.x) * mw / 65535);
        const LONG py = mon.top + static_cast<LONG>(static_cast<int64_t>(e.y) * mh / 65535);
        const LONG ax = static_cast<LONG>((static_cast<int64_t>(px) - vx) * 65535 / (vw - 1));
        const LONG ay = static_cast<LONG>((static_cast<int64_t>(py) - vy) * 65535 / (vh - 1));
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        in.mi.dx = ax;
        in.mi.dy = ay;
        if (e.type == InputType::MouseMove) {
            SendInput(1, &in, sizeof(in));
            return;
        }
        if (e.button > 4)
            return;
        static const DWORD down[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                                     MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
        static const DWORD up[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP,
                                   MOUSEEVENTF_XUP};
        INPUT seq[2];
        seq[0] = in;
        INPUT& click = seq[1];
        click = INPUT{};
        click.type = INPUT_MOUSE;
        click.mi.dwFlags = e.down ? down[e.button] : up[e.button];
        click.mi.mouseData = e.button >= 3 ? (e.button == 3 ? XBUTTON1 : XBUTTON2) : 0;
        SendInput(2, seq, sizeof(INPUT));
        return;
    }
    case InputType::Wheel:
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = static_cast<DWORD>(static_cast<long>(e.wheel) * WHEEL_DELTA / 120);
        SendInput(1, &in, sizeof(in));
        return;
    case InputType::Key:
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = static_cast<WORD>(e.scan & 0xff);
        in.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (e.scan & 0xff00)
            in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (!e.down)
            in.ki.dwFlags |= KEYEVENTF_KEYUP;
        SendInput(1, &in, sizeof(in));
        return;
    }
}
