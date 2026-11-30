#include "d3d11_nv12_converter.h"

#include "dxgi_frame_source.h"

using Microsoft::WRL::ComPtr;

namespace remoteflash::media::windows {

void D3d11Nv12Converter::reset() {
    inViews_.clear();
    outViews_.clear();
    vp_.Reset();
    enum_.Reset();
    vctx_.Reset();
    vdev_.Reset();
}

bool D3d11Nv12Converter::initialize(const FrameSource& source, int width, int height, int fps) {
    reset();
    const auto* capture = dynamic_cast<const DxgiFrameSource*>(&source);
    if (!capture)
        return false;
    ID3D11Device* device = capture->device();
    ID3D11DeviceContext* context = capture->context();
    if (!device || !context)
        return false;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&vdev_))) || FAILED(context->QueryInterface(IID_PPV_ARGS(&vctx_))))
        return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = cd.OutputWidth = static_cast<UINT>(width);
    cd.InputHeight = cd.OutputHeight = static_cast<UINT>(height);
    cd.InputFrameRate = cd.OutputFrameRate = {static_cast<UINT>(fps), 1};
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (FAILED(vdev_->CreateVideoProcessorEnumerator(&cd, &enum_)) ||
        FAILED(vdev_->CreateVideoProcessor(enum_.Get(), 0, &vp_)))
        return false;

    vctx_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
    in.RGB_Range = 0;  // full range RGB desktop
    vctx_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &in);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out{};
    out.YCbCr_Matrix = 1;  // BT.709
    out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetOutputColorSpace(vp_.Get(), &out);
    return true;
}

bool D3d11Nv12Converter::convert(Frame& source, Frame& destination) {
    auto* src = static_cast<ID3D11Texture2D*>(source.nativeHandle());
    auto* dst = static_cast<ID3D11Texture2D*>(destination.nativeHandle());
    if (!src || !dst)
        return false;

    // The views hold a reference to their texture, so the pointer keys stay valid.
    if (inViews_.size() > 16)
        inViews_.clear();
    if (outViews_.size() > 32)
        outViews_.clear();

    auto& in = inViews_[src];
    if (!in) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC d{};
        d.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev_->CreateVideoProcessorInputView(src, enum_.Get(), &d, &in))) {
            inViews_.erase(src);
            return false;
        }
    }
    auto& out = outViews_[dst];
    if (!out) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC d{};
        d.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(vdev_->CreateVideoProcessorOutputView(dst, enum_.Get(), &d, &out))) {
            outViews_.erase(dst);
            return false;
        }
    }

    D3D11_VIDEO_PROCESSOR_STREAM s{};
    s.Enable = TRUE;
    s.pInputSurface = in.Get();
    return SUCCEEDED(vctx_->VideoProcessorBlt(vp_.Get(), out.Get(), 0, 1, &s));
}

}  // namespace remoteflash::media::windows
