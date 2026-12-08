#include "media_backend.h"

#include "d3d11_video_converter.h"
#include "dxgi_frame_source.h"
#include "ffmpeg_encoder.h"

namespace remoteflash::media {

MediaBackend createMediaBackend() {
    return {std::make_unique<windows::DxgiFrameSource>(), std::make_unique<windows::D3d11VideoConverter>(),
            std::make_unique<windows::FfmpegEncoder>()};
}

EncoderCaps probeEncoderCaps(unsigned vendorId) {
    return windows::probeEncoderCaps(vendorId);
}

}  // namespace remoteflash::media
