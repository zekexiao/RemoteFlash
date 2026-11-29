#pragma once

#include <atomic>
#include <cstdint>

// Cross-thread host state. The network thread writes the session configuration
// as it arrives from the client; the capture loop reads it to clamp its
// adaptive ceilings.
struct HostSharedState {
    // run is the process-wide shutdown flag.
    std::atomic<bool> run{true};

    // Client-driven session configuration (SessionConfig reliable message). Zero
    // means "no client preference"; the host's own configured limits always stay
    // the upper bound. Clipboard sync can be disabled per session.
    std::atomic<uint32_t> clientCapBitrateMbps{0};
    std::atomic<int> clientCapFps{0};
    std::atomic<bool> clipEnabled{false};  // until client config arrives
};

extern HostSharedState g_shared;
