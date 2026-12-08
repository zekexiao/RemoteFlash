#include "x11_keyboard.h"

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape
#include <poll.h>

#include <set>

#include "remoteflash/hid_keyboard.h"
#include "remoteflash/log.h"
#include "stream_client.h"

using namespace remoteflash;

bool X11KeyboardGrab::start(StreamClient* client) {
    stop();
    client_ = client;
    quit_ = false;
    thread_ = std::thread(&X11KeyboardGrab::run, this);
    return true;
}

void X11KeyboardGrab::stop() {
    quit_ = true;
    if (thread_.joinable())
        thread_.join();
}

void X11KeyboardGrab::run() {
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        log::warn("client: keyboard capture unavailable (no X display)\n");
        return;
    }
    // Held keys report one press, like the Windows hook: the host repeats.
    Bool supported = False;
    XkbSetDetectableAutoRepeat(dpy, True, &supported);
    std::set<uint16_t> pressed;
    bool grabbed = false;
    unsigned long grabWindow = 0;

    auto release = [&] {
        if (!grabbed)
            return;
        XUngrabKeyboard(dpy, CurrentTime);
        XFlush(dpy);
        grabbed = false;
        // Keys went to the grab, not to Avalonia; release them on the host.
        if (client_ && !pressed.empty())
            client_->postReleaseAll();
        pressed.clear();
        log::info("client: keyboard capture off\n");
    };

    while (!quit_) {
        const unsigned long window = window_.load();
        const bool want = wanted_.load() && window != 0;
        if (grabbed && (!want || window != grabWindow))
            release();
        if (want && !grabbed) {
            const int r = XGrabKeyboard(dpy, window, False, GrabModeAsync, GrabModeAsync, CurrentTime);
            if (r == GrabSuccess) {
                grabbed = true;
                grabWindow = window;
                pressed.clear();
                log::info("client: keyboard capture on\n");
            }
            // AlreadyGrabbed / NotViewable: retry on the next tick.
        }
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (!grabbed || (ev.type != KeyPress && ev.type != KeyRelease))
                continue;
            const bool down = ev.type == KeyPress;
            if (ev.xkey.keycode < 8)
                continue;
            const auto usage = evdevToHidUsage(static_cast<uint16_t>(ev.xkey.keycode - 8));
            if (!usage)
                continue;
            // An up for a key pressed before the grab is still forwarded: its
            // down reached the host through Avalonia, which will not see the up.
            if (down && !pressed.insert(*usage).second)
                continue;
            if (!down)
                pressed.erase(*usage);
            if (client_)
                client_->postKey(kHidPageKeyboard, *usage, down);
        }
        pollfd pfd{ConnectionNumber(dpy), POLLIN, 0};
        poll(&pfd, 1, grabbed ? 20 : 50);
    }
    release();
    XCloseDisplay(dpy);
}
