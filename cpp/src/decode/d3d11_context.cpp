// Shared D3D11 device (C++ port of rust context.rs). Keep comments ASCII.
#include "decode/d3d11_context.h"
#include "env_util.h"

#include <windows.h>
#include <cstdlib>
#include <cstdio>

namespace wdy {

ComPtr<IDXGIAdapter> D3d11Context::find_adapter(uint32_t vendor, uint32_t device) {
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) throw D3d11Error("CreateDXGIFactory1 failed");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> a1;
        if (factory->EnumAdapters1(i, &a1) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        a1->GetDesc1(&desc);
        if (desc.VendorId == vendor && desc.DeviceId == device) {
            ComPtr<IDXGIAdapter> out;
            if (FAILED(a1.As(&out))) throw D3d11Error("IDXGIAdapter QI failed");
            return out;
        }
    }
    char msg[128];
    std::snprintf(msg, sizeof(msg), "adapter %04x:%04x not found", vendor, device);
    throw D3d11Error(msg);
}

std::unique_ptr<D3d11Context> D3d11Context::create(std::string adapter_spec) {
    if (adapter_spec.empty()) {
        adapter_spec = env_utf8("WDY_DECODE_ADAPTER");
    }
    auto trim = [](std::string s) -> std::string {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return {};
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    adapter_spec = trim(adapter_spec);
    if (adapter_spec.empty() || adapter_spec == "Auto" || adapter_spec == "auto") adapter_spec.clear();

    ComPtr<IDXGIAdapter> adapter;
    if (!adapter_spec.empty()) {
        size_t colon = adapter_spec.find(':');
        if (colon == std::string::npos)
            throw D3d11Error("WDY_DECODE_ADAPTER needs vendor:device");
        uint32_t vendor = (uint32_t)std::strtoul(adapter_spec.substr(0, colon).c_str(), nullptr, 16);
        uint32_t devid = (uint32_t)std::strtoul(adapter_spec.substr(colon + 1).c_str(), nullptr, 16);
        if (!vendor && !devid) throw D3d11Error("WDY_DECODE_ADAPTER parse failed");
        adapter = find_adapter(vendor, devid);
    }

    auto ctx = std::unique_ptr<D3d11Context>(new D3d11Context());
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_DRIVER_TYPE driver = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        adapter.Get(), driver, nullptr, flags, levels, 2,
        D3D11_SDK_VERSION, &ctx->device_, &got, &ctx->context_);
    if (FAILED(hr)) throw D3d11Error("D3D11CreateDevice failed");
    if (!ctx->device_ || !ctx->context_) throw D3d11Error("D3D11CreateDevice returned null");

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx->device_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    ctx->gate_ = std::make_shared<std::mutex>();
    return ctx;
}

std::unique_ptr<D3d11Context> D3d11Context::clone() const {
    auto c = std::unique_ptr<D3d11Context>(new D3d11Context());
    c->device_ = device_;
    c->context_ = context_;
    c->gate_ = gate_;
    return c;
}

} // namespace wdy
