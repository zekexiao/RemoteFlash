#pragma once

#include <windows.h>

#include <functional>

// Reports IP interface add/remove/state changes to the session. The session
// socket is not re-bound on Windows, so the callback only asks the session to
// re-probe its paths: an authenticated record from the new source rebinds the
// paths on the host, and a live session moves to the best surviving standby.
class NetworkMonitor {
public:
    explicit NetworkMonitor(std::function<void()> onChanged);
    ~NetworkMonitor();

    NetworkMonitor(const NetworkMonitor&) = delete;
    NetworkMonitor& operator=(const NetworkMonitor&) = delete;

    // Called by the Win32 notification trampoline on a system thread.
    void notify() const {
        if (onChanged_)
            onChanged_();
    }

private:
    std::function<void()> onChanged_;
    HANDLE handle_ = nullptr;
};
