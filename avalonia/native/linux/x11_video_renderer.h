#pragma once

#include <cstdint>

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
class X11VideoRenderer {
public:
    X11VideoRenderer() = default;
    ~X11VideoRenderer();
    X11VideoRenderer(const X11VideoRenderer&) = delete;
    X11VideoRenderer& operator=(const X11VideoRenderer&) = delete;

    bool attach(unsigned long window);
    bool render(const CpuFrame& frame);

private:
    bool ensureImage(int width, int height);
    void destroyImage();
    void updateSize();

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
};

}  // namespace remoteflash
