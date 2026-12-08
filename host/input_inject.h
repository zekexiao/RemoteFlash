#pragma once

#include <atomic>
#include <cstdint>

#include "media/media.h"

namespace remoteflash {
struct InputOpMsg;
}

extern std::atomic<uint64_t> g_inpMoves;
extern std::atomic<uint64_t> g_inpButtons;
extern std::atomic<uint64_t> g_inpKeys;

// v3 injection: the network thread owns the InputPipeline and calls these on
// the host. Coordinates are normalized 0..65535 over the captured monitor
// `mon` (pixel space shared with the capture backend; on Windows thanks to
// Per-Monitor V2 awareness). Implemented per platform: SendInput on Windows,
// XTest on Linux/X11.

// One executed InputOp of the active session.
void injectInputOp(const remoteflash::InputOpMsg& op, const remoteflash::media::DisplayBounds& mon);

// Realtime pointer move already normalized to 0..65535 over the monitor.
void injectPointerMove(uint16_t x, uint16_t y, const remoteflash::media::DisplayBounds& mon);

// Release every key/button the host currently holds down for the session
// (activation change, session teardown).
void injectReleaseAllHeld();

// Ctrl+V for a validated versioned paste.
void injectPasteShortcut();
