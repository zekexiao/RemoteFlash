#pragma once

#include <memory>

namespace remoteflash {
class StreamClient;
namespace detail {
struct KeyboardHookImpl;
}  // namespace detail
}  // namespace remoteflash

// Captures physical keyboard input on its own thread while the session view
// owns the keyboard. The low-level callback never touches Avalonia state or the
// GUI thread, so a busy renderer cannot delay system input. Mapped keys are queued
// on the session from the hook thread; injected events are left to Windows so
// same-desktop loopback does not echo the host's own input.
class KeyboardHook {
public:
    KeyboardHook();
    ~KeyboardHook();
    KeyboardHook(const KeyboardHook&) = delete;
    KeyboardHook& operator=(const KeyboardHook&) = delete;

    // Starts the worker thread; capture stays off until setEnabled(true).
    // Returns false when the thread did not come up. The client must outlive
    // stop().
    bool start(remoteflash::StreamClient* client);
    void stop();

    // Asynchronous. Enabling installs the hook; disabling uninstalls it and
    // releases anything it still holds on the host.
    void setEnabled(bool enabled);

    // True while the hook is installed. Keys that still reach Avalonia during
    // that time are injected (host paste, loopback) and must not be forwarded
    // again.
    bool active() const;

private:
    std::unique_ptr<remoteflash::detail::KeyboardHookImpl> impl_;
};
