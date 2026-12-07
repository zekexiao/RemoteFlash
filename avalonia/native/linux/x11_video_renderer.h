#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "linux_decoder.h"

struct SwsContext;
struct _XDisplay;
struct _XImage;

namespace remoteflash {

// Presents decoded frames in an X11 child window owned by the Avalonia
// NativeControlHost. Colour conversion and scaling run in swscale; the result
// is copied with MIT-SHM (plain XPutImage when the server has no SHM). The
// picture is letterboxed to keep the host aspect ratio, matching the D3D11
// presenter on Windows. All calls come from the decode thread.
// Remote pointer in picture coordinates (0..1), composited by the presenter.
struct RemoteCursor {
    bool visible = false;
    double x = 0;
    double y = 0;
    int shape = 0;

    bool operator==(const RemoteCursor&) const = default;
};

class X11VideoRenderer {
public:
    X11VideoRenderer() = default;
    ~X11VideoRenderer();
    X11VideoRenderer(const X11VideoRenderer&) = delete;
    X11VideoRenderer& operator=(const X11VideoRenderer&) = delete;

    bool attach(unsigned long window);
    bool render(std::shared_ptr<CpuFrame> frame, const RemoteCursor& cursor);
    // Between frames: redraws the last picture after a resize or expose and
    // moves the pointer sprite, touching only the pixels it covers.
    void refresh(const RemoteCursor& cursor);

private:
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
    };

    bool ensureImage(int width, int height);
    void destroyImage();
    bool updateSize();
    void drawCursor(const RemoteCursor& cursor);
    Rect restoreCursor();
    void put(const Rect& r);

    _XDisplay* dpy_ = nullptr;
    unsigned long window_ = 0;
    void* gc_ = nullptr;
    _XImage* image_ = nullptr;
    void* shm_ = nullptr;  // XShmSegmentInfo*
    bool useShm_ = false;
    int winW_ = 0, winH_ = 0;
    int imgW_ = 0, imgH_ = 0;
    SwsContext* sws_ = nullptr;
    int swsSrcW_ = 0, swsSrcH_ = 0, swsSrcFmt_ = -1, swsDstW_ = 0, swsDstH_ = 0;
    std::shared_ptr<CpuFrame> last_;
    Rect picture_;
    RemoteCursor drawn_;
    std::vector<uint32_t> backup_;
    Rect backupRect_;
    bool backupValid_ = false;
};

}  // namespace remoteflash
