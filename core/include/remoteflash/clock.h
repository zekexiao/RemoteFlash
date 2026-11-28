#pragma once

#include <chrono>
#include <cstdint>

namespace remoteflash {

// Monotonic microseconds. On Windows this is QPC based, so two processes on the
// same machine share the same timeline.
inline uint64_t nowUs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

}  // namespace remoteflash
