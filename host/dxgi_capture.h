#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <string>

namespace remoteflash {

// Desktop Duplication capture of one monitor. Frames stay on the GPU.
// Note: the mouse cursor is not part of the duplicated image.
class DxgiCapture {
public:
    enum class Status { Frame, Timeout, Lost, Error };

    // Picks the Nth output across all adapters and creates a device on its adapter.
    bool init(int monitorIndex);
    // (Re)creates the duplication. Fails while a secure desktop is showing.
    bool duplicate();
    bool ready() const { return dup_ != nullptr; }

    // On Status::Frame, `tex` is valid until release().
    Status acquire(int timeoutMs, Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex);
    void release();

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    int width() const { return width_; }
    int height() const { return height_; }
    unsigned vendorId() const { return vendorId_; }
    // Position and size of the captured output in virtual screen coordinates.
    RECT monitorRect() const { return monitorRect_; }
    const std::string& description() const { return description_; }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dup_;
    int width_ = 0;
    int height_ = 0;
    unsigned vendorId_ = 0;
    RECT monitorRect_{};
    bool held_ = false;
    std::string description_;
};

}  // namespace remoteflash
