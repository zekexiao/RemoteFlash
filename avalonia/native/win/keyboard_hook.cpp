#include "keyboard_hook.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#include "remoteflash/hid_keyboard.h"
#include "remoteflash/log.h"
#include "stream_client.h"

namespace {

constexpr UINT kCaptureMessage = WM_APP + 0x51;

}  // namespace

namespace remoteflash::detail {

struct KeyboardHookImpl {
    remoteflash::StreamClient* client = nullptr;
    std::thread thread;
    std::atomic<bool> active{false};
    std::atomic<bool> quit{false};
    DWORD threadId = 0;
    HHOOK hook = nullptr;          // hook thread only
    std::set<uint16_t> pressed;    // hook thread only
    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool ready = false;

    // Hook thread only: maps one physical key and queues it. Returns false for
    // keys the table does not cover, so the callback can let them through.
    bool forward(int scanCode, bool extended, bool down) {
        const uint8_t scan = static_cast<uint8_t>(scanCode & 0xFF);
        const auto usage = hidScanToUsage(scan, extended);
        if (!usage)
            return false;
        if (down) {
            if (!pressed.insert(*usage).second)
                return true;  // host generates repeats; also drops our own echo
        } else if (pressed.erase(*usage) == 0) {
            // A physical up for a key captured before the hook was installed:
            // let it through so nothing stays stuck in the local input state.
            return false;
        }
        if (client)
            client->postKey(kHidPageKeyboard, *usage, down);
        return true;
    }

    void applyEnabled(bool enabled) {
        if (enabled) {
            if (active.load())
                return;
            if (hook == nullptr)
                hook = SetWindowsHookExW(WH_KEYBOARD_LL, proc, GetModuleHandleW(nullptr), 0);
            if (hook == nullptr) {
                log::warn("client: keyboard capture unavailable (error %lu)\n", GetLastError());
                return;
            }
            pressed.clear();
            active.store(true);
            log::info("client: keyboard capture on\n");
            return;
        }
        const bool wasActive = active.exchange(false);
        if (hook != nullptr) {
            UnhookWindowsHookEx(hook);
            hook = nullptr;
        }
        if (wasActive) {
            // The GUI thread does not see these keys, so release them here
            // before the hook goes away.
            if (client)
                client->postReleaseAll();
            pressed.clear();
            log::info("client: keyboard capture off\n");
        }
    }

    void run() {
        MSG msg;
        // Force the thread queue into existence so PostThreadMessage works.
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        threadId = GetCurrentThreadId();
        self = this;
        {
            std::lock_guard lk(readyMutex);
            ready = true;
        }
        readyCv.notify_all();
        if (!quit.load()) {
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == kCaptureMessage)
                    applyEnabled(msg.wParam != 0);
            }
        }
        applyEnabled(false);
        self = nullptr;
    }

    static LRESULT CALLBACK proc(int code, WPARAM wParam, LPARAM lParam) {
        KeyboardHookImpl* impl = self;
        if (code != HC_ACTION || impl == nullptr)
            return CallNextHookEx(nullptr, code, wParam, lParam);
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        // Host SendInput is marked injected. In a same-desktop loopback session
        // those are the remote machine's own events, so leave them alone.
        if (kb->flags & LLKHF_INJECTED)
            return CallNextHookEx(nullptr, code, wParam, lParam);
        const bool down = wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN;
        const bool up = wParam == WM_KEYUP || wParam == WM_SYSKEYUP;
        if ((down || up) && impl->forward(kb->scanCode, (kb->flags & LLKHF_EXTENDED) != 0, down))
            return 1;
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    // A low-level hook runs on the thread that installed it, and every session
    // owns its own hook thread, so each thread keeps its own instance.
    static thread_local KeyboardHookImpl* self;
};

thread_local KeyboardHookImpl* KeyboardHookImpl::self = nullptr;

}  // namespace remoteflash::detail

using remoteflash::detail::KeyboardHookImpl;

KeyboardHook::KeyboardHook() = default;

KeyboardHook::~KeyboardHook() {
    stop();
}

bool KeyboardHook::start(remoteflash::StreamClient* client) {
    stop();
    impl_ = std::make_unique<KeyboardHookImpl>();
    impl_->client = std::move(client);
    impl_->thread = std::thread([impl = impl_.get()] { impl->run(); });
    std::unique_lock lk(impl_->readyMutex);
    impl_->readyCv.wait_for(lk, std::chrono::seconds(1), [this] { return impl_->ready; });
    const bool ready = impl_->ready;
    lk.unlock();
    if (!ready)
        stop();
    return ready;
}

void KeyboardHook::stop() {
    if (!impl_)
        return;
    impl_->quit.store(true);
    {
        std::unique_lock lk(impl_->readyMutex);
        impl_->readyCv.wait_for(lk, std::chrono::seconds(1), [this] { return impl_->ready; });
    }
    if (impl_->threadId != 0)
        PostThreadMessageW(impl_->threadId, WM_QUIT, 0, 0);
    if (impl_->thread.joinable())
        impl_->thread.join();
    impl_.reset();
}

void KeyboardHook::setEnabled(bool enabled) {
    if (!impl_ || impl_->threadId == 0)
        return;
    PostThreadMessageW(impl_->threadId, kCaptureMessage, enabled ? 1 : 0, 0);
}

bool KeyboardHook::active() const {
    return impl_ && impl_->active.load();
}
