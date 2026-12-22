#define NOMINMAX
// Composition swapchain handle-leak bisect.
// modes: switch | device | sc_noget | sc_get | sc_present | sc_keepdev | sc_keepdev_flush
// usage: dxgi_leak_probe [cycles=20] [mode]
#include "decode/d3d11_context.h"
#include "native_stats.h"
#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <psapi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

static long long private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return (long long)pmc.PrivateUsage;
    return 0;
}
static DWORD handle_count() { DWORD n = 0; GetProcessHandleCount(GetCurrentProcess(), &n); return n; }

struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIFactory2> factory;
    bool create() {
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL got{};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
            levels, 2, D3D11_SDK_VERSION, &device, &got, &context);
        if (FAILED(hr)) return false;
        ComPtr<ID3D11Multithread> mt;
        if (SUCCEEDED(device.As(&mt))) mt->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        device->QueryInterface(IID_PPV_ARGS(&dxgi));
        dxgi->GetAdapter(&adapter);
        adapter->GetParent(IID_PPV_ARGS(&factory));
        return factory != nullptr;
    }
};

int main(int argc, char** argv) {
    int cycles = argc > 1 ? std::atoi(argv[1]) : 20;
    const char* mode = argc > 2 ? argv[2] : "sc_get";
    unsigned out_w = argc > 3 ? (unsigned)std::atoi(argv[3]) : 800;
    unsigned out_h = argc > 4 ? (unsigned)std::atoi(argv[4]) : 450;
    bool noget = std::strcmp(mode, "sc_noget") == 0;
    bool present = std::strcmp(mode, "sc_present") == 0;
    bool flush = std::strcmp(mode, "sc_keepdev_flush") == 0;
    bool keepdev = flush || std::strcmp(mode, "sc_keepdev") == 0 || std::strcmp(mode, "sc_keepdev_discard") == 0
                || std::strcmp(mode, "sc_keepdev_buf3") == 0;
    bool device_only = std::strcmp(mode, "device") == 0;
    bool discard = std::strcmp(mode, "sc_keepdev_discard") == 0;
    UINT buffer_count = std::strcmp(mode, "sc_keepdev_buf3") == 0 ? 3 : 2;
    std::printf("cycles=%d mode=%s\n", cycles, mode);

    if (std::strcmp(mode, "switch") == 0) {
        // An explicit selection of the default GPU exercises the same replacement
        // path as a switch to another adapter, including on single-GPU hosts.
        auto first = wdy::D3d11Context::create("Auto");
        ComPtr<IDXGIDevice> device;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(first->device()->QueryInterface(IID_PPV_ARGS(&device))) ||
            FAILED(device->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc))) return 1;
        char spec[32];
        std::snprintf(spec, sizeof(spec), "%04x:%04x", desc.VendorId, desc.DeviceId);
        device.Reset();
        adapter.Reset();
        for (int i = 0; i < cycles; ++i) {
            auto next = wdy::D3d11Context::create(i % 2 ? "Auto" : spec);
            first->trim_device();
            first = std::move(next);
            std::printf("switch %d: devices=%lld handles=%lu\n", i, wdy::stats().devices.load(), handle_count());
        }
        return wdy::stats().devices.load() == 1 ? 0 : 1;
    }

    Gpu shared;
    if (keepdev && !shared.create()) { std::printf("shared device failed\n"); return 1; }

    for (int i = 0; i <= cycles; ++i) {
        if (i < cycles) {
            if (device_only) {
                Gpu g;
                g.create();
            } else if (keepdev) {
                DXGI_SWAP_CHAIN_DESC1 d{};
                d.Width = out_w; d.Height = out_h;
                d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                d.SampleDesc.Count = 1;
                d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                d.BufferCount = buffer_count;
                d.Scaling = DXGI_SCALING_STRETCH;
                d.SwapEffect = discard ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
                ComPtr<IDXGISwapChain1> sc;
                HRESULT hr = shared.factory->CreateSwapChainForComposition(shared.device.Get(), &d, nullptr, &sc);
                if (FAILED(hr)) { std::printf("CreateSwapChain failed 0x%08X\n", (unsigned)hr); return 1; }
                if (!noget) {
                    ComPtr<ID3D11Texture2D> back;
                    sc->GetBuffer(0, IID_PPV_ARGS(&back));
                    if (present) sc->Present(0, 0);
                }
            } else {
                Gpu g;
                if (!g.create()) { std::printf("device failed\n"); return 1; }
                DXGI_SWAP_CHAIN_DESC1 d{};
                d.Width = out_w; d.Height = out_h;
                d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                d.SampleDesc.Count = 1;
                d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                d.BufferCount = 2;
                d.Scaling = DXGI_SCALING_STRETCH;
                d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
                ComPtr<IDXGISwapChain1> sc;
                HRESULT hr = g.factory->CreateSwapChainForComposition(g.device.Get(), &d, nullptr, &sc);
                if (FAILED(hr)) { std::printf("CreateSwapChain failed 0x%08X\n", (unsigned)hr); return 1; }
                if (!noget) {
                    ComPtr<ID3D11Texture2D> back;
                    sc->GetBuffer(0, IID_PPV_ARGS(&back));
                    if (present) sc->Present(0, 0);
                }
            }
        }
        // Player::stop flushes after releasing the renderer. Measure that ordering separately.
        if (flush) shared.context->Flush();
        std::printf("cycle %3d: priv=%lldMB handles=%lu\n", i, private_bytes() / (1024 * 1024), (unsigned long)handle_count());
        std::fflush(stdout);
    }
    // Async DWM/driver cleanup check: do handles drop after idling?
    Sleep(5000);
    std::printf("after 5s idle: handles=%lu\n", (unsigned long)handle_count());
    if (keepdev) {
        shared.context->Flush();
        std::printf("after final flush: handles=%lu\n", (unsigned long)handle_count());
    }
    return 0;
}
