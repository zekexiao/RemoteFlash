#pragma once

#include <X11/Xlib.h>

#include <mutex>
#include <thread>

namespace remoteflash::x11 {

// Catches X protocol errors raised on this thread while in scope, instead of
// Xlib's default handler, which exits the process. The handler is process
// wide, so traps are serialized and errors from other threads go to the
// previous handler.
class ErrorTrap {
public:
    explicit ErrorTrap(Display* dpy) : dpy_(dpy), lock_(mutex()) {
        XSync(dpy_, False);
        active() = this;
        previous() = XSetErrorHandler(&handler);
    }
    ~ErrorTrap() {
        XSync(dpy_, False);
        XSetErrorHandler(previous());
        active() = nullptr;
    }
    ErrorTrap(const ErrorTrap&) = delete;
    ErrorTrap& operator=(const ErrorTrap&) = delete;

    // Flushes outstanding requests and reports whether any of them failed.
    bool failed() {
        XSync(dpy_, False);
        return error_ != 0;
    }

private:
    static int handler(Display* dpy, XErrorEvent* event) {
        if (ErrorTrap* trap = active(); trap && trap->owner_ == std::this_thread::get_id()) {
            trap->error_ = event->error_code;
            return 0;
        }
        return previous() ? previous()(dpy, event) : 0;
    }
    static std::mutex& mutex() {
        static std::mutex m;
        return m;
    }
    static ErrorTrap*& active() {
        static ErrorTrap* trap = nullptr;
        return trap;
    }
    static XErrorHandler& previous() {
        static XErrorHandler h = nullptr;
        return h;
    }

    Display* dpy_;
    std::thread::id owner_ = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock_;
    int error_ = 0;
};

}  // namespace remoteflash::x11
