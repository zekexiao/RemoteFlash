#pragma once

#include <cstdint>

// Pointer state in desktop pixels, sampled by the network thread for
// CursorPos. `shape` is a remoteflash::CursorShape code.
struct CursorSample {
    int x = 0;
    int y = 0;
    bool showing = false;
    uint8_t shape = 0;
};

// Returns false when the system pointer cannot be queried right now.
bool sampleCursor(CursorSample& out);
