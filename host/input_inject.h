#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "remoteflash/protocol.h"

namespace remoteflash {
struct InputEvent;
}

extern std::atomic<uint64_t> g_inpMoves;
extern std::atomic<uint64_t> g_inpButtons;
extern std::atomic<uint64_t> g_inpKeys;

// Injects one input event. Mouse coordinates are normalized over the captured
// monitor whose position in the virtual desktop is `mon`.
void injectInput(const remoteflash::InputEvent& e, const RECT& mon);
