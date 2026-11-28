#pragma once

#include <atomic>

// Cross-thread host state. The network thread writes the session configuration
// as it arrives from the client; the capture loop reads it to clamp its
// adaptive ceilings. g_run is the process-wide shutdown flag.
extern std::atomic<bool> g_run;
extern std::atomic<uint32_t> g_clientCapBitrateMbps;
extern std::atomic<int> g_clientCapFps;
extern std::atomic<bool> g_clipEnabled;  // until client config arrives
