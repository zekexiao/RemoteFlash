#include "cursor_shape.h"

#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape

#include <algorithm>
#include <cstdlib>
#include <string_view>

#include "remoteflash/protocol.h"
#include "x11_display.h"

using namespace remoteflash;

namespace {

// Cursor theme names (Xcursor / CSS) -> remoteflash shape. Toolkits set
// themed cursors by name, which XFixes reports alongside the image.
uint8_t shapeFromName(std::string_view n) {
    auto is = [&](std::initializer_list<std::string_view> names) {
        for (const auto& candidate : names)
            if (n == candidate)
                return true;
        return false;
    };
    CursorShape s = CursorShape::Arrow;
    if (is({"xterm", "text", "ibeam", "vertical-text"}))
        s = CursorShape::IBeam;
    else if (is({"watch", "wait"}))
        s = CursorShape::Wait;
    else if (is({"left_ptr_watch", "progress", "half-busy"}))
        s = CursorShape::AppStarting;
    else if (is({"crosshair", "cross", "tcross", "cell"}))
        s = CursorShape::Cross;
    else if (is({"hand", "hand1", "hand2", "pointer", "pointing_hand", "grab", "grabbing", "openhand", "closedhand"}))
        s = CursorShape::Hand;
    else if (is({"not-allowed", "no-drop", "forbidden", "circle", "crossed_circle"}))
        s = CursorShape::No;
    else if (is({"fleur", "move", "all-scroll", "size_all"}))
        s = CursorShape::SizeAll;
    else if (is({"sb_v_double_arrow", "ns-resize", "n-resize", "s-resize", "row-resize", "v_double_arrow", "size_ver",
                 "top_side", "bottom_side"}))
        s = CursorShape::SizeNS;
    else if (is({"sb_h_double_arrow", "ew-resize", "e-resize", "w-resize", "col-resize", "h_double_arrow", "size_hor",
                 "left_side", "right_side"}))
        s = CursorShape::SizeWE;
    else if (is({"nwse-resize", "nw-resize", "se-resize", "size_fdiag", "top_left_corner", "bottom_right_corner"}))
        s = CursorShape::SizeNWSE;
    else if (is({"nesw-resize", "ne-resize", "sw-resize", "size_bdiag", "top_right_corner", "bottom_left_corner"}))
        s = CursorShape::SizeNESW;
    else if (is({"question_arrow", "help", "whats_this", "left_ptr_help"}))
        s = CursorShape::Help;
    else if (is({"sb_up_arrow", "up-arrow", "center_ptr"}))
        s = CursorShape::UpArrow;
    return static_cast<uint8_t>(s);
}

// Core-font cursors (XCreateFontCursor, e.g. stock xterm) carry no name, so
// recognise the I-beam from its image: a tall, narrow glyph with the hotspot
// in the middle and a serif as wide as the glyph on its top row. The
// vertical double arrow has the same outline but tapers to a point.
uint8_t shapeFromImage(const XFixesCursorImage& image) {
    const int w = image.width, h = image.height;
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (image.pixels[static_cast<size_t>(y) * w + x] >> 24) {
                minX = std::min(minX, x);
                maxX = std::max(maxX, x);
                minY = std::min(minY, y);
                maxY = std::max(maxY, y);
            }
    if (maxX < 0)
        return static_cast<uint8_t>(CursorShape::Arrow);
    const int boxW = maxX - minX + 1, boxH = maxY - minY + 1;
    const bool centered =
        std::abs(2 * image.xhot - (minX + maxX)) <= 2 && std::abs(2 * image.yhot - (minY + maxY)) <= 4;
    int topRow = 0;
    for (int x = minX; x <= maxX; ++x)
        if (image.pixels[static_cast<size_t>(minY) * w + x] >> 24)
            ++topRow;
    if (centered && boxW * 3 <= boxH * 2 && topRow * 5 >= boxW * 3)
        return static_cast<uint8_t>(CursorShape::IBeam);
    return static_cast<uint8_t>(CursorShape::Arrow);
}

struct XCursorState {
    x11::DisplayConnection dpy;
    bool fixes = false;
    int fixesEvent = 0;
    unsigned long serial = 0;
    uint8_t shape = static_cast<uint8_t>(CursorShape::Arrow);
    bool initialized = false;

    XCursorState() {
        if (!dpy)
            return;
        int error = 0;
        fixes = XFixesQueryExtension(dpy.get(), &fixesEvent, &error);
        if (fixes)
            XFixesSelectCursorInput(dpy.get(), DefaultRootWindow(dpy.get()), XFixesDisplayCursorNotifyMask);
    }

    void refreshShape() {
        XFixesCursorImage* image = XFixesGetCursorImage(dpy.get());
        if (!image)
            return;
        if (image->cursor_serial != serial || !initialized) {
            serial = image->cursor_serial;
            shape = image->name && *image->name ? shapeFromName(image->name) : shapeFromImage(*image);
            initialized = true;
        }
        XFree(image);
    }

    void pump() {
        bool changed = !initialized;
        while (XPending(dpy.get()) > 0) {
            XEvent ev;
            XNextEvent(dpy.get(), &ev);
            if (fixes && ev.type == fixesEvent + XFixesCursorNotify)
                changed = true;
        }
        if (changed && fixes)
            refreshShape();
    }
};

}  // namespace

bool sampleCursor(CursorSample& out) {
    static XCursorState state;
    if (!state.dpy)
        return false;
    state.pump();
    Window root = 0, child = 0;
    int rootX = 0, rootY = 0, winX = 0, winY = 0;
    unsigned mask = 0;
    if (!XQueryPointer(state.dpy.get(), DefaultRootWindow(state.dpy.get()), &root, &child, &rootX, &rootY, &winX, &winY,
                       &mask))
        return false;
    out.x = rootX;
    out.y = rootY;
    // X11 has no global "cursor hidden" flag; applications hide it with a
    // blank cursor image, which the client simply draws as nothing new.
    out.showing = true;
    out.shape = state.shape;
    return true;
}
