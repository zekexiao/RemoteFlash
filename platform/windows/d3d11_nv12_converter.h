#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <unordered_map>

#include "media.h"

namespace remoteflash::media::windows {

// GPU BGRA -> NV12 (BT.709, limited range) using the D3D11 video processor.
class D3d11Nv12Converter final : public PixelConverter {
public:
    bool initialize(const FrameSource& source, int width, int height, int fps) override;
    bool convert(Frame& source, Frame& destination) override;
    void reset() override;

private:
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> vdev_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> vctx_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> inViews_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>> outViews_;
};

}  // namespace remoteflash::media::windows
