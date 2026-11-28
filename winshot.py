import ctypes
import sys
from ctypes import wintypes

u = ctypes.windll.user32
g = ctypes.windll.gdi32
# DPI awareness must precede every other win32 call: without it Windows
# virtualizes coordinates and GetWindowRect/PrintWindow see only a scaled-down
# fraction of the real window.
try:
    u.SetProcessDPIAware()
except Exception:
    pass


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ('biSize', wintypes.DWORD),
        ('biWidth', ctypes.c_long),
        ('biHeight', ctypes.c_long),
        ('biPlanes', wintypes.WORD),
        ('biBitCount', wintypes.WORD),
        ('biCompression', wintypes.DWORD),
        ('biSizeImage', wintypes.DWORD),
        ('biXPelsPerMeter', ctypes.c_long),
        ('biYPelsPerMeter', ctypes.c_long),
        ('biClrUsed', wintypes.DWORD),
        ('biClrImportant', wintypes.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [('bmiHeader', BITMAPINFOHEADER), ('bmiColors', wintypes.DWORD * 3)]


def find_window(title):
    found = []
    CB = ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)
    def cb(h, l):
        ln = u.GetWindowTextLengthW(h)
        if ln:
            buf = ctypes.create_unicode_buffer(ln + 1)
            u.GetWindowTextW(h, buf, ln + 1)
            if buf.value == title:
                found.insert(0, h)
            elif title in buf.value:
                found.append(h)
        return True
    u.EnumWindows(CB(cb), 0)
    return found[0] if found else None


def snap(title, out):
    hwnd = u.FindWindowW(None, title) or find_window(title)
    if not hwnd:
        print('window not found:', title)
        return False
    r = wintypes.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    hdc = u.GetWindowDC(hwnd)
    memdc = g.CreateCompatibleDC(hdc)
    bmp = g.CreateCompatibleBitmap(hdc, w, h)
    g.SelectObject(memdc, bmp)
    ok = u.PrintWindow(hwnd, memdc, 2)
    bi = BITMAPINFO()
    bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bi.bmiHeader.biWidth = w
    bi.bmiHeader.biHeight = -h
    bi.bmiHeader.biPlanes = 1
    bi.bmiHeader.biBitCount = 32
    bi.bmiHeader.biCompression = 0
    buf = (ctypes.c_char * (w * h * 4))()
    g.GetDIBits(memdc, bmp, 0, h, buf, ctypes.byref(bi), 0)
    from PIL import Image
    im = Image.frombytes('RGBA', (w, h), bytes(buf), 'raw', 'BGRA')
    im.convert('RGB').save(out)
    u.ReleaseDC(hwnd, hdc)
    g.DeleteDC(memdc)
    g.DeleteObject(bmp)
    print('saved', out, w, h, 'printwindow:', ok)
    return True


if __name__ == '__main__':
    snap(sys.argv[1] if len(sys.argv) > 1 else 'remoteflash', sys.argv[2] if len(sys.argv) > 2 else 'shot.png')
