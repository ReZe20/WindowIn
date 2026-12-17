#define NOMINMAX
// Micro-probe: when does a D3D11VA-like texture array's private commit return?
// create device (+ optional composition swapchain) -> create NV12 4K 32-slice
// array (BIND_DECODER) -> release array -> Flush+Trim -> measure.
// usage: pool_release_probe [swapchain 0|1]
#include <windows.h>
#include <psapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "psapi.lib")

static long long priv() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)))
        return (long long)pmc.PrivateUsage / (1024 * 1024);
    return 0;
}

int main(int argc, char** argv) {
    bool with_sc = argc > 1 && std::atoi(argv[1]) != 0;
    std::printf("start priv=%lldMB swapchain=%d\n", priv(), with_sc ? 1 : 0);
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl{};
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, 2, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    std::printf("device hr=0x%08lX priv=%lldMB\n", (unsigned long)hr, priv());
    if (FAILED(hr)) return 1;
    IDXGIDevice3* dg3 = nullptr;
    ComPtr<IDXGISwapChain1> sc;
    {
        IDXGIDevice* dg = nullptr;
        dev->QueryInterface(IID_PPV_ARGS(&dg));
        if (dg) {
            dg->QueryInterface(IID_PPV_ARGS(&dg3));
            IDXGIAdapter* ad = nullptr;
            dg->GetAdapter(&ad);
            IDXGIFactory2* fac = nullptr;
            if (ad) { ad->GetParent(IID_PPV_ARGS(&fac)); ad->Release(); }
            if (with_sc && fac) {
                DXGI_SWAP_CHAIN_DESC1 d{};
                d.Width = 800; d.Height = 450; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                d.BufferCount = 2; d.Scaling = DXGI_SCALING_STRETCH;
                d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
                HRESULT hs = fac->CreateSwapChainForComposition(dev, &d, nullptr, &sc);
                std::printf("swapchain hr=0x%08lX priv=%lldMB\n", (unsigned long)hs, priv());
            }
            if (fac) fac->Release();
            dg->Release();
        }
    }
    for (int iter = 1; iter <= 2; ++iter) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 3840; desc.Height = 2160;
        desc.MipLevels = 1; desc.ArraySize = 32;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* tex = nullptr;
        hr = dev->CreateTexture2D(&desc, nullptr, &tex);
        std::printf("iter %d: create 4Kx32 NV12 hr=0x%08lX priv=%lldMB\n", iter, (unsigned long)hr, priv());
        if (with_sc && sc) sc->Present(0, 0);
        if (tex) { tex->Release(); tex = nullptr; }
        Sleep(30);
        std::printf("iter %d: released array priv=%lldMB\n", iter, priv());
        ctx->Flush();
        if (dg3) { dg3->Trim(); Sleep(30); std::printf("iter %d: after Flush+Trim priv=%lldMB\n", iter, priv()); }
    }
    if (dg3) dg3->Release();
    if (with_sc && sc) {
        sc.Reset();
        Sleep(30);
        std::printf("swapchain released priv=%lldMB\n", priv());
    }
    ctx->Release(); dev->Release();
    Sleep(50);
    std::printf("released device priv=%lldMB\n", priv());
    return 0;
}
