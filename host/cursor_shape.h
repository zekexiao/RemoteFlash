#pragma once

#include <algorithm>
#include <cstdint>

#include "media/media.h"
#include "remoteflash/protocol.h"

// Pointer state in physical desktop pixels, sampled by the network thread for
// CursorPos. `shape` is a remoteflash::CursorShape code.
struct CursorSample {
    int x = 0;
    int y = 0;
    bool showing = false;
    uint8_t shape = 0;
};

// Returns false when the system pointer cannot be queried right now.
bool sampleCursor(CursorSample& out);

inline remoteflash::CursorPos cursorPosition(const CursorSample& sample,
                                             const remoteflash::media::DisplayBounds& bounds) {
    const auto normalize = [](int point, int start, int end) {
        const int extent = std::max(1, end - start - 1);
        return static_cast<uint16_t>(static_cast<int64_t>(std::clamp(point - start, 0, extent)) * 65535 / extent);
    };
    const bool inside =
        sample.x >= bounds.left && sample.x < bounds.right && sample.y >= bounds.top && sample.y < bounds.bottom;
    return {normalize(sample.x, bounds.left, bounds.right), normalize(sample.y, bounds.top, bounds.bottom),
            static_cast<uint8_t>(inside && sample.showing), sample.shape};
}
