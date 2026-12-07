#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace remoteflash {
struct InputOpMsg;
}

extern std::atomic<uint64_t> g_inpMoves;
extern std::atomic<uint64_t> g_inpButtons;
extern std::atomic<uint64_t> g_inpKeys;

// v3 injection: the network thread owns the InputPipeline and calls these on
// the host. Coordinates are normalized 0..65535 over the captured monitor
// `mon` (pixel space shared with DXGI thanks to Per-Monitor V2 awareness).

// One executed InputOp of a session.
void injectInputOp(uint64_t sessionId, const remoteflash::InputOpMsg& op, const RECT& mon);

// Realtime pointer move already normalized to 0..65535 over the monitor.
void injectPointerMove(uint16_t x, uint16_t y, const RECT& mon);

// Release every key/button held down by `sessionId` that no other session still
// holds (activation change, focus loss, session teardown).
void injectReleaseAllHeld(uint64_t sessionId);

// Ctrl+V for a validated versioned paste.
void injectPasteShortcut();
