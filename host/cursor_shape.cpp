#include "cursor_shape.h"

#include <windows.h>

#include <algorithm>
#include <vector>

#include "remoteflash/protocol.h"

using namespace remoteflash;

namespace {

std::vector<uint32_t> renderCursorPixels(HCURSOR cursor) {
    const int w = std::max(1, GetSystemMetrics(SM_CXCURSOR));
    const int h = std::max(1, GetSystemMetrics(SM_CYCURSOR));
    std::vector<uint32_t> pixels(size_t(w) * size_t(h));
    HDC screen = GetDC(nullptr);
    if (!screen)
        return {};
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    if (!dc || !bmp) {
        if (bmp)
            DeleteObject(bmp);
        if (dc)
            DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return {};
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    PatBlt(dc, 0, 0, w, h, BLACKNESS);
    if (!DrawIconEx(dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL)) {
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return {};
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    if (GetDIBits(dc, bmp, 0, static_cast<UINT>(h), pixels.data(), &info, DIB_RGB_COLORS) == 0)
        pixels.clear();
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return pixels;
}

// Returns the remoteflash cursor-shape code for the given cursor handle,
// capturing pixels for custom cursors.
uint8_t systemCursorShape(HCURSOR cursor) {
    struct Entry {
        LPCSTR resource;
        CursorShape shape;
        std::vector<uint32_t> pixels;
    };
    static Entry entries[] = {
        {IDC_ARROW, CursorShape::Arrow, {}},       {IDC_IBEAM, CursorShape::IBeam, {}},
        {IDC_WAIT, CursorShape::Wait, {}},         {IDC_CROSS, CursorShape::Cross, {}},
        {IDC_HAND, CursorShape::Hand, {}},         {IDC_NO, CursorShape::No, {}},
        {IDC_SIZEALL, CursorShape::SizeAll, {}},   {IDC_SIZENS, CursorShape::SizeNS, {}},
        {IDC_SIZEWE, CursorShape::SizeWE, {}},     {IDC_SIZENWSE, CursorShape::SizeNWSE, {}},
        {IDC_SIZENESW, CursorShape::SizeNESW, {}}, {IDC_APPSTARTING, CursorShape::AppStarting, {}},
        {IDC_HELP, CursorShape::Help, {}},         {IDC_UPARROW, CursorShape::UpArrow, {}},
    };
    static HCURSOR cachedCursor = nullptr;
    static uint8_t cachedShape = static_cast<uint8_t>(CursorShape::Arrow);
    if (cursor == cachedCursor)
        return cachedShape;

    const std::vector<uint32_t> current = renderCursorPixels(cursor);
    uint8_t shape = static_cast<uint8_t>(CursorShape::Arrow);
    if (!current.empty()) {
        for (Entry& e : entries) {
            if (e.pixels.empty()) {
                if (HCURSOR system = LoadCursor(nullptr, e.resource))
                    e.pixels = renderCursorPixels(system);
            }
            if (!e.pixels.empty() && e.pixels == current) {
                shape = static_cast<uint8_t>(e.shape);
                break;
            }
        }
    }
    cachedCursor = cursor;
    cachedShape = shape;
    return shape;
}

}  // namespace

bool sampleCursor(CursorSample& out) {
    CURSORINFO cursorInfo{};
    cursorInfo.cbSize = sizeof(cursorInfo);
    POINT physical{};
    if (!GetCursorInfo(&cursorInfo) || !GetPhysicalCursorPos(&physical))
        return false;
    out.x = physical.x;
    out.y = physical.y;
    out.showing = (cursorInfo.flags & CURSOR_SHOWING) != 0;
    out.shape = systemCursorShape(cursorInfo.hCursor);
    return true;
}
