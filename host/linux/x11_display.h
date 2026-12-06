#pragma once

#include <X11/Xlib.h>
#undef CursorShape

namespace remoteflash::x11 {

// Xlib connections are not shared between threads: every host thread that
// talks to the X server (capture, input/cursor on the network thread,
// clipboard) opens its own connection to $DISPLAY.
class DisplayConnection {
public:
    DisplayConnection() : dpy_(XOpenDisplay(nullptr)) {}
    ~DisplayConnection() {
        if (dpy_)
            XCloseDisplay(dpy_);
    }
    DisplayConnection(const DisplayConnection&) = delete;
    DisplayConnection& operator=(const DisplayConnection&) = delete;

    Display* get() const { return dpy_; }
    explicit operator bool() const { return dpy_ != nullptr; }

private:
    Display* dpy_;
};

}  // namespace remoteflash::x11
