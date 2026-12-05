"""PostMessage-driven input injection for the remoteflash control center.

SendInput/mouse_event never reach the control-center window in this environment, but
PostMessage with WM_LBUTTONDOWN/UP and WM_CHAR does - verified working.
Coordinates are PHYSICAL pixels in the window's client area (the process is
made DPI-aware first so Win32 reports true geometry).
"""
import ctypes
import sys
import time
from ctypes import wintypes

u = ctypes.windll.user32
try:
    u.SetProcessDPIAware()
except Exception:
    pass


def find_window(subtitle='remoteflash'):
    found = []
    CB = ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)

    def cb(h, l):
        ln = u.GetWindowTextLengthW(h)
        if ln:
            buf = ctypes.create_unicode_buffer(ln + 1)
            u.GetWindowTextW(h, buf, ln + 1)
            if buf.value == subtitle:
                found.insert(0, h)
            elif subtitle in buf.value:
                found.append(h)
        return True

    u.EnumWindows(CB(cb), 0)
    return found[0] if found else None


def click(hwnd, x, y):
    lp = (y << 16) | x
    u.PostMessageW(hwnd, 0x0201, 1, lp)   # WM_LBUTTONDOWN
    u.PostMessageW(hwnd, 0x0202, 0, lp)   # WM_LBUTTONUP


def type_text(hwnd, text):
    for ch in text:
        u.PostMessageW(hwnd, 0x0102, ord(ch), 0)  # WM_CHAR
        time.sleep(0.01)


if __name__ == '__main__':
    hwnd = find_window()
    if not hwnd:
        print('window not found')
        sys.exit(1)
    if sys.argv[1] == 'click':
        click(hwnd, int(sys.argv[2]), int(sys.argv[3]))
    elif sys.argv[1] == 'type':
        type_text(hwnd, sys.argv[2])
    print('ok')
