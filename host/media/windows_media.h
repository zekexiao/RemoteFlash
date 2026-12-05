#pragma once

#include <memory>

#include "media.h"

namespace remoteflash::media::windows {

struct MediaBackend {
    std::unique_ptr<FrameSource> capture;
    std::unique_ptr<PixelConverter> converter;
    std::unique_ptr<VideoEncoder> encoder;
};

MediaBackend createMediaBackend();

}  // namespace remoteflash::media::windows
