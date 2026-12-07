#include "x11_video_renderer.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

#include "remoteflash/log.h"

namespace remoteflash {

X11VideoRenderer::~X11VideoRenderer() {
    destroyImage();
    sws_freeContext(sws_);
    if (dpy_) {
        if (gc_)
            XFreeGC(dpy_, static_cast<GC>(gc_));
        XCloseDisplay(dpy_);
    }
}

bool X11VideoRenderer::attach(unsigned long window) {
    dpy_ = XOpenDisplay(nullptr);
    if (!dpy_) {
        log::error("client: cannot open X display for video\n");
        return false;
    }
    window_ = window;
    XWindowAttributes attrs{};
    if (!XGetWindowAttributes(dpy_, window_, &attrs) || attrs.depth < 24) {
        log::error("client: video window needs a 24/32-bit TrueColor visual\n");
        return false;
    }
    // Only structure events: pointer and keyboard events must keep flowing to
    // the Avalonia parent window.
    XSelectInput(dpy_, window_, StructureNotifyMask | ExposureMask);
    gc_ = XCreateGC(dpy_, window_, 0, nullptr);
    useShm_ = XShmQueryExtension(dpy_) && !std::getenv("REMOTEFLASH_X11_NO_SHM");
    winW_ = attrs.width;
    winH_ = attrs.height;
    return true;
}

void X11VideoRenderer::updateSize() {
    while (XPending(dpy_) > 0) {
        XEvent ev;
        XNextEvent(dpy_, &ev);
        if (ev.type == ConfigureNotify && ev.xconfigure.window == window_) {
            winW_ = ev.xconfigure.width;
            winH_ = ev.xconfigure.height;
        }
    }
}

void X11VideoRenderer::destroyImage() {
    if (!image_)
        return;
    auto* shm = static_cast<XShmSegmentInfo*>(shm_);
    if (shm) {
        XShmDetach(dpy_, shm);
        XSync(dpy_, False);
        image_->data = nullptr;
        XDestroyImage(image_);
        shmdt(shm->shmaddr);
        delete shm;
        shm_ = nullptr;
    } else {
        std::free(image_->data);
        image_->data = nullptr;
        XDestroyImage(image_);
    }
    image_ = nullptr;
    imgW_ = imgH_ = 0;
}

bool X11VideoRenderer::ensureImage(int width, int height) {
    if (image_ && imgW_ == width && imgH_ == height)
        return true;
    destroyImage();
    const int screen = DefaultScreen(dpy_);
    XWindowAttributes attrs{};
    XGetWindowAttributes(dpy_, window_, &attrs);
    Visual* visual = attrs.visual ? attrs.visual : DefaultVisual(dpy_, screen);
    const unsigned depth = static_cast<unsigned>(attrs.depth ? attrs.depth : DefaultDepth(dpy_, screen));
    if (useShm_) {
        auto* shm = new XShmSegmentInfo{};
        image_ = XShmCreateImage(dpy_, visual, depth, ZPixmap, nullptr, shm, static_cast<unsigned>(width),
                                 static_cast<unsigned>(height));
        if (image_) {
            shm->shmid = shmget(IPC_PRIVATE, static_cast<size_t>(image_->bytes_per_line) * height, IPC_CREAT | 0600);
            if (shm->shmid >= 0) {
                shm->shmaddr = image_->data = static_cast<char*>(shmat(shm->shmid, nullptr, 0));
                shm->readOnly = False;
                const bool ok = XShmAttach(dpy_, shm);
                XSync(dpy_, False);
                shmctl(shm->shmid, IPC_RMID, nullptr);
                if (ok) {
                    shm_ = shm;
                    std::memset(image_->data, 0, static_cast<size_t>(image_->bytes_per_line) * height);
                    imgW_ = width;
                    imgH_ = height;
                    return image_->bits_per_pixel == 32;
                }
                shmdt(shm->shmaddr);
            }
            image_->data = nullptr;
            XDestroyImage(image_);
            image_ = nullptr;
        }
        delete shm;
        // Remote X servers (ssh -X) cannot share memory with us.
        useShm_ = false;
    }
    image_ = XCreateImage(dpy_, visual, depth, ZPixmap, 0, nullptr, static_cast<unsigned>(width),
                          static_cast<unsigned>(height), 32, 0);
    if (!image_)
        return false;
    image_->data = static_cast<char*>(std::calloc(static_cast<size_t>(image_->bytes_per_line), height));
    imgW_ = width;
    imgH_ = height;
    return image_->bits_per_pixel == 32;
}

bool X11VideoRenderer::render(const CpuFrame& cpu) {
    const AVFrame* f = cpu.frame;
    if (!dpy_ || !f || f->width <= 0 || f->height <= 0)
        return false;
    updateSize();
    if (winW_ <= 0 || winH_ <= 0 || !ensureImage(winW_, winH_))
        return false;

    // Letterbox: fit the picture inside the window, centred.
    int dstW = winW_, dstH = winH_;
    if (static_cast<int64_t>(f->width) * winH_ > static_cast<int64_t>(winW_) * f->height)
        dstH = std::max(1, static_cast<int>(static_cast<int64_t>(winW_) * f->height / f->width));
    else
        dstW = std::max(1, static_cast<int>(static_cast<int64_t>(winH_) * f->width / f->height));
    dstW &= ~1;
    dstH &= ~1;
    if (dstW <= 0 || dstH <= 0)
        return false;
    const int x0 = (winW_ - dstW) / 2, y0 = (winH_ - dstH) / 2;

    if (!sws_ || swsSrcW_ != f->width || swsSrcH_ != f->height || swsSrcFmt_ != f->format || swsDstW_ != dstW ||
        swsDstH_ != dstH) {
        sws_freeContext(sws_);
        const bool same = dstW == f->width && dstH == f->height;
        sws_ = sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format), dstW, dstH,
                              AV_PIX_FMT_BGRA, same ? SWS_POINT : SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_)
            return false;
        const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(sws_, coeffs, f->color_range == AVCOL_RANGE_JPEG ? 1 : 0, coeffs, 1, 0, 1 << 16,
                                 1 << 16);
        swsSrcW_ = f->width;
        swsSrcH_ = f->height;
        swsSrcFmt_ = f->format;
        swsDstW_ = dstW;
        swsDstH_ = dstH;
        // A resize leaves stale picture in the new borders.
        std::memset(image_->data, 0, static_cast<size_t>(image_->bytes_per_line) * imgH_);
    }
    uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(image_->data) + static_cast<ptrdiff_t>(y0) * image_->bytes_per_line +
                           static_cast<ptrdiff_t>(x0) * 4,
                       nullptr, nullptr, nullptr};
    const int dstStride[4] = {image_->bytes_per_line, 0, 0, 0};
    sws_scale(sws_, f->data, f->linesize, 0, f->height, dst, dstStride);

    if (shm_)
        XShmPutImage(dpy_, window_, static_cast<GC>(gc_), image_, 0, 0, 0, 0, static_cast<unsigned>(imgW_),
                     static_cast<unsigned>(imgH_), False);
    else
        XPutImage(dpy_, window_, static_cast<GC>(gc_), image_, 0, 0, 0, 0, static_cast<unsigned>(imgW_),
                  static_cast<unsigned>(imgH_));
    // The SHM buffer is reused for the next frame; wait until the server has
    // read it.
    XSync(dpy_, False);
    return true;
}

}  // namespace remoteflash
