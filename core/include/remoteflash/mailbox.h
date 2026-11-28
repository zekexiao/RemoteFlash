#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

namespace remoteflash {

// Single-slot, latest-wins handoff between two threads: a new value replaces
// an unconsumed one instead of queueing behind it.
template <typename T>
class Mailbox {
public:
    // Returns true if an unconsumed value was replaced (i.e. dropped).
    bool put(T v) {
        bool dropped;
        {
            std::lock_guard lk(m_);
            dropped = slot_.has_value();
            slot_ = std::move(v);
        }
        cv_.notify_one();
        return dropped;
    }

    std::optional<T> take() {
        std::lock_guard lk(m_);
        return std::exchange(slot_, std::nullopt);
    }

    template <typename Rep, typename Period>
    std::optional<T> waitTake(std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock lk(m_);
        cv_.wait_for(lk, timeout, [&] { return slot_.has_value(); });
        return std::exchange(slot_, std::nullopt);
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::optional<T> slot_;
};

}  // namespace remoteflash
