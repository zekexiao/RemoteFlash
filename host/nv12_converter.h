#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <unordered_map>

namespace remoteflash {

// GPU BGRA -> NV12 (BT.709, limited range) using the D3D11 video processor.
class Nv12Converter {
public:
    bool init(ID3D11Device* device, ID3D11DeviceContext* context, int width, int height, int fps);
    // `dst` must be a non-array NV12 texture created with D3D11_BIND_RENDER_TARGET.
    bool convert(ID3D11Texture2D* src, ID3D11Texture2D* dst);
    void reset();

private:
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> vdev_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> vctx_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> inViews_;
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>> outViews_;
};

}  // namespace remoteflash
