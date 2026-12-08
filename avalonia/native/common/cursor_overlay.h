#pragma once

#include <cstdint>
#include <vector>

namespace remoteflash {

// Remote pointer in normalized picture coordinates.
struct RemoteCursor {
    bool visible = false;
    double x = 0;
    double y = 0;
    int shape = 0;

    bool operator==(const RemoteCursor&) const = default;
};

struct PixelRect {
    int x = 0, y = 0, w = 0, h = 0;
};

class CursorOverlay {
public:
    // Drawing starts a new backup. Restore before drawing again on the same picture.
    PixelRect draw(char* pixels, int stride, const PixelRect& picture, const RemoteCursor& cursor);
    PixelRect restore(char* pixels, int stride);

private:
    std::vector<uint32_t> backup_;
    PixelRect painted_;
};

}  // namespace remoteflash
