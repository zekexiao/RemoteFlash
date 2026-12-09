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
    SelectObject(dc, old);
    if (GetDIBits(dc, bmp, 0, static_cast<UINT>(h), pixels.data(), &info, DIB_RGB_COLORS) != h)
        pixels.clear();
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return pixels;
}

uint8_t systemCursorShape(HCURSOR cursor) {
    struct Entry {
        LPCTSTR resource;
        CursorShape shape;
        HCURSOR handle;
        std::vector<uint32_t> pixels;
    };
    static Entry entries[] = {
        {IDC_ARROW, CursorShape::Arrow, nullptr, {}},       {IDC_IBEAM, CursorShape::IBeam, nullptr, {}},
        {IDC_WAIT, CursorShape::Wait, nullptr, {}},         {IDC_CROSS, CursorShape::Cross, nullptr, {}},
        {IDC_HAND, CursorShape::Hand, nullptr, {}},         {IDC_NO, CursorShape::No, nullptr, {}},
        {IDC_SIZEALL, CursorShape::SizeAll, nullptr, {}},   {IDC_SIZENS, CursorShape::SizeNS, nullptr, {}},
        {IDC_SIZEWE, CursorShape::SizeWE, nullptr, {}},     {IDC_SIZENWSE, CursorShape::SizeNWSE, nullptr, {}},
        {IDC_SIZENESW, CursorShape::SizeNESW, nullptr, {}}, {IDC_APPSTARTING, CursorShape::AppStarting, nullptr, {}},
        {IDC_HELP, CursorShape::Help, nullptr, {}},         {IDC_UPARROW, CursorShape::UpArrow, nullptr, {}},
    };
    static HCURSOR cachedCursor = nullptr;
    static uint8_t cachedShape = static_cast<uint8_t>(CursorShape::Arrow);
    if (cursor == cachedCursor)
        return cachedShape;

    cachedCursor = cursor;
    cachedShape = static_cast<uint8_t>(CursorShape::Arrow);
    if (!cursor)
        return cachedShape;
    for (Entry& e : entries) {
        if (!e.handle)
            e.handle = LoadCursor(nullptr, e.resource);
        if (cursor == e.handle)
            return cachedShape = static_cast<uint8_t>(e.shape);
    }

    const std::vector<uint32_t> current = renderCursorPixels(cursor);
    if (!current.empty()) {
        for (Entry& e : entries) {
            if (e.pixels.empty() && e.handle)
                e.pixels = renderCursorPixels(e.handle);
            if (e.pixels == current)
                return cachedShape = static_cast<uint8_t>(e.shape);
        }
    }
    return cachedShape;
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
