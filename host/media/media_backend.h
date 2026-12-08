#pragma once

#include <memory>

#include "media.h"

namespace remoteflash::media {

// The platform media stack: DXGI + D3D11 + AMF/NVENC on Windows, X11 (XShm)
// + swscale + VAAPI/NVENC/x264 on Linux.
struct MediaBackend {
    std::unique_ptr<FrameSource> capture;
    std::unique_ptr<PixelConverter> converter;
    std::unique_ptr<VideoEncoder> encoder;
};

MediaBackend createMediaBackend();
EncoderCaps probeEncoderCaps(unsigned vendorId);

}  // namespace remoteflash::media
