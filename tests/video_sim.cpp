// Full-screen synthetic video source for capture-throughput checks.
//
// Presents a GPU-generated, high-detail moving image through a flip-model
// DXGI swapchain, one full-screen triangle per frame, exactly the presentation
// path a video player uses. That keeps the desktop updating at the display rate
// without the CPU-side upload cost of a WPF/WriteableBitmap source, so the host
// really is measured on its capture and encode path.
//
//   remoteflash_video_sim [seconds]      (default 30)
//
// Prints one "NNN fps" line per second and a final summary to stdout. Not part
// of CTest: it needs a desktop and takes over the screen for its run.
#define UNICODE
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kTexSize = 2048;

const char* kShader = R"(
cbuffer Params : register(b0) {
    float2 offset;
    float  t;
    float  pad;
};
Texture2D    tex : register(t0);
SamplerState smp : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
    o.uv = p;
    return o;
}

float4 PS(VSOut i) : SV_Target {
    float2 uv = i.uv * 0.7 + offset;
    float3 c = tex.SampleLevel(smp, uv, 0).rgb;
    float band = 0.5 + 0.5 * sin((i.uv.y * 1.0 + t * 0.45) * 24.0 + i.uv.x * 6.0);
    c *= 0.72 + 0.28 * band;
    return float4(c, 1.0);
}
)";

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_DESTROY || (msg == WM_KEYDOWN && wparam == VK_ESCAPE)) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

std::vector<uint8_t> buildTexture() {
    std::vector<uint8_t> tex(static_cast<size_t>(kTexSize) * kTexSize * 4);
    const auto clamp = [](double v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); };
    for (int y = 0; y < kTexSize; ++y) {
        const double fy = y * 0.018;
        const int row = y * kTexSize * 4;
        for (int x = 0; x < kTexSize; ++x) {
            const double fx = x * 0.018;
            const double a = std::sin(fx * 1.6 + fy * 0.9 + std::sin(fx * 0.31) * 2.1);
            const double b = std::sin(fy * 2.1 - fx * 1.2 + std::cos(fy * 0.23) * 1.6);
            const double c = std::sin((fx + fy) * 3.4 + std::sin(fx * 0.53 + fy * 0.47) * 1.2);
            const int d = ((x * 37 + y * 91) & 7) - 3;
            const int o = row + x * 4;
            tex[o + 0] = clamp(128 + 72.0 * a + 44.0 * c + d);
            tex[o + 1] = clamp(128 + 70.0 * b + 40.0 * c + d);
            tex[o + 2] = clamp(128 + 60.0 * a - 52.0 * b + d);
            tex[o + 3] = 255;
        }
    }
    return tex;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    int seconds = 30;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::wcscmp(argv[i], L"--seconds") == 0)
            seconds = static_cast<int>(std::wcstol(argv[i + 1], nullptr, 10));
        else if (std::wcscmp(argv[i], L"--fps") == 0) {
            // Accepted for symmetry with the host; presentation is vsync bound.
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const int width = GetSystemMetrics(SM_CXSCREEN);
    const int height = GetSystemMetrics(SM_CYSCREEN);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"remoteflash_video_sim";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, L"remoteflash_video_sim", L"remoteflash video sim",
                                WS_POPUP | WS_VISIBLE, 0, 0, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        std::printf("CreateWindow failed\n");
        return 1;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &device, &level, &context))) {
        std::printf("D3D11CreateDevice failed\n");
        return 1;
    }

    ComPtr<IDXGIFactory2> factory;
    {
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        device.As(&dxgiDevice);
        dxgiDevice->GetAdapter(&adapter);
        adapter->GetParent(IID_PPV_ARGS(&factory));
    }

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = width;
    scd.Height = height;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> swapchain;
    if (FAILED(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &scd, nullptr, nullptr, &swapchain))) {
        std::printf("CreateSwapChainForHwnd failed\n");
        return 1;
    }

    ComPtr<ID3D11RenderTargetView> rtv;
    {
        ComPtr<ID3D11Texture2D> backbuffer;
        swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuffer));
        device->CreateRenderTargetView(backbuffer.Get(), nullptr, &rtv);
    }

    ComPtr<ID3DBlob> vsBlob, psBlob, errors;
    if (FAILED(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "VS", "vs_4_0", 0, 0, &vsBlob,
                          &errors))) {
        std::printf("VS compile: %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return 1;
    }
    if (FAILED(D3DCompile(kShader, std::strlen(kShader), nullptr, nullptr, nullptr, "PS", "ps_4_0", 0, 0, &psBlob,
                          &errors))) {
        std::printf("PS compile: %s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return 1;
    }
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

    ComPtr<ID3D11Texture2D> texture;
    {
        auto pixels = buildTexture();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kTexSize;
        td.Height = kTexSize;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = pixels.data();
        data.SysMemPitch = kTexSize * 4;
        texture = nullptr;
        device->CreateTexture2D(&td, &data, &texture);
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    device->CreateShaderResourceView(texture.Get(), nullptr, &srv);

    ComPtr<ID3D11SamplerState> sampler;
    {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&sd, &sampler);
    }

    ComPtr<ID3D11Buffer> params;
    {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&bd, nullptr, &params);
    }

    const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const auto start = std::chrono::steady_clock::now();
    auto report = start;
    long long presents = 0;
    long long windowFrames = 0;
    float elapsed = 0.0f;

    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                std::printf("VIDEO_SIM stops on request\n");
                return 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const auto now = std::chrono::steady_clock::now();
        const float t = std::chrono::duration<float>(now - start).count();
        if (t >= seconds)
            break;
        elapsed = t;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        context->Map(params.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        auto* p = static_cast<float*>(mapped.pData);
        p[0] = std::fmod(t * 0.11f, 1.0f);
        p[1] = std::fmod(t * 0.07f, 1.0f);
        p[2] = t;
        p[3] = 0.0f;
        context->Unmap(params.Get(), 0);

        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(), nullptr, 0);
        context->PSSetShader(ps.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, params.GetAddressOf());
        context->PSSetShaderResources(0, 1, srv.GetAddressOf());
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        context->Draw(3, 0);

        swapchain->Present(1, 0);
        ++presents;
        ++windowFrames;
        if (now - report >= std::chrono::seconds(1)) {
            std::printf("%lld fps\n", windowFrames);
            std::fflush(stdout);
            windowFrames = 0;
            report = now;
        }
    }

    std::printf("VIDEO_SIM frames=%lld active=%.2fs fps=%.1f size=%dx%d\n", presents, elapsed,
                elapsed > 0 ? presents / elapsed : 0.0, width, height);
    DestroyWindow(hwnd);
    return 0;
}
