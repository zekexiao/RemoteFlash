#include "dxgi_frame_source.h"

#include <d3d10.h>

#include <cstdio>
#include "remoteflash/log.h"

using Microsoft::WRL::ComPtr;

namespace remoteflash::media::windows {

static std::string narrow(const wchar_t* w) {
    char buf[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf) - 1, nullptr, nullptr);
    return buf;
}

bool DxgiFrameSource::initialize(const CaptureOptions& options) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return false;

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    int index = 0;
    bool found = false;
    for (UINT a = 0; !found && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            if (index++ == options.monitorIndex) {
                found = true;
                break;
            }
        }
    }
    if (!found) {
        remoteflash::log::error("capture: monitor %d not found (%d available)\n", options.monitorIndex, index);
        return false;
    }

    DXGI_ADAPTER_DESC1 ad{};
    adapter->GetDesc1(&ad);
    DXGI_OUTPUT_DESC od{};
    output->GetDesc(&od);
    format_.bounds = {od.DesktopCoordinates.left, od.DesktopCoordinates.top,
                      od.DesktopCoordinates.right, od.DesktopCoordinates.bottom};
    format_.vendorId = ad.VendorId;
    format_.description = narrow(od.DeviceName) + " on " + narrow(ad.Description);

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                         D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
                                         ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(hr)) {
        remoteflash::log::error("capture: D3D11CreateDevice failed 0x%08lx\n", static_cast<unsigned long>(hr));
        return false;
    }
    // The encoder uses this device from inside FFmpeg/the vendor runtime.
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(context_.As(&mt)))
        mt->SetMultithreadProtected(TRUE);

    return SUCCEEDED(output.As(&output_));
}

bool DxgiFrameSource::restart() {
    release();
    dup_.Reset();
    if (FAILED(output_->DuplicateOutput(device_.Get(), &dup_)))
        return false;
    DXGI_OUTDUPL_DESC d{};
    dup_->GetDesc(&d);
    format_.width = static_cast<int>(d.ModeDesc.Width);
    format_.height = static_cast<int>(d.ModeDesc.Height);
    return true;
}

CaptureStatus DxgiFrameSource::acquire(int timeoutMs, FramePtr& frame) {
    if (!dup_)
        return CaptureStatus::DeviceLost;
    release();
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    const HRESULT hr = dup_->AcquireNextFrame(static_cast<UINT>(timeoutMs), &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        return CaptureStatus::Timeout;
    if (FAILED(hr)) {
        // Mode change, desktop switch (UAC, lock screen), or driver reset.
        dup_.Reset();
        return CaptureStatus::DeviceLost;
    }
    held_ = true;
    // LastPresentTime == 0 means only the pointer moved; the image is unchanged.
    if (info.LastPresentTime.QuadPart == 0) {
        release();
        return CaptureStatus::Timeout;
    }
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(res.As(&texture))) {
        release();
        return CaptureStatus::Error;
    }
    frame = std::make_unique<D3d11Frame>(std::move(texture));
    return CaptureStatus::Captured;
}

void DxgiFrameSource::release() noexcept {
    if (held_ && dup_)
        dup_->ReleaseFrame();
    held_ = false;
}

}  // namespace remoteflash::media::windows
