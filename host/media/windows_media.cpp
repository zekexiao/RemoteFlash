#include "windows_media.h"

#include "d3d11_video_converter.h"
#include "dxgi_frame_source.h"
#include "ffmpeg_encoder.h"

namespace remoteflash::media::windows {

MediaBackend createMediaBackend() {
    return {std::make_unique<DxgiFrameSource>(), std::make_unique<D3d11VideoConverter>(),
            std::make_unique<FfmpegEncoder>()};
}

}  // namespace remoteflash::media::windows
