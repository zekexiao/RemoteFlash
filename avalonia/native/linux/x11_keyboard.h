#pragma once

#include <atomic>
#include <thread>

namespace remoteflash {
class StreamClient;
}

// Linux counterpart of the Windows low-level keyboard hook: while enabled it
// grabs the X keyboard on the video window, so global shortcuts (Super,
// Alt+Tab, ...) reach the host instead of the local window manager. Keys are
// read on its own X connection and thread and queued on the session directly;
// Avalonia does not see them during the grab. Disabling ungrabs and releases
// everything the grab forwarded.
class X11KeyboardGrab {
public:
    X11KeyboardGrab() = default;
    ~X11KeyboardGrab() { stop(); }
    X11KeyboardGrab(const X11KeyboardGrab&) = delete;
    X11KeyboardGrab& operator=(const X11KeyboardGrab&) = delete;

    bool start(remoteflash::StreamClient* client);
    void stop();
    void setWindow(unsigned long window) { window_ = window; }
    void setEnabled(bool enabled) { wanted_ = enabled; }

private:
    void run();

    remoteflash::StreamClient* client_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> wanted_{false};
    std::atomic<unsigned long> window_{0};
};
