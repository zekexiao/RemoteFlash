#include "windows_media.h"

#include "d3d11_nv12_converter.h"
#include "dxgi_frame_source.h"
#include "ffmpeg_encoder.h"

namespace remoteflash::media::windows {

MediaBackend createMediaBackend() {
    return {std::make_unique<DxgiFrameSource>(), std::make_unique<D3d11Nv12Converter>(),
            std::make_unique<FfmpegEncoder>()};
}

}  // namespace remoteflash::media::windows
