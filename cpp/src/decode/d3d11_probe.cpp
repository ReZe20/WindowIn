// L2b probe: headless D3D11 device creation (no window, no playback).
#include "decode/d3d11_context.h"

#include <cstdio>

int main(int argc, char** argv) {
    try {
        std::string spec = argc > 1 ? argv[1] : "";
        auto ctx = wdy::D3d11Context::create(spec);
        std::printf("D3D11 device=%p context=%p\n", (void*)ctx->device(), (void*)ctx->context());
        // Video support implies ID3D11VideoDevice is available.
        Microsoft::WRL::ComPtr<ID3D11VideoDevice> vd;
        HRESULT hr = ctx->device()->QueryInterface(IID_PPV_ARGS(&vd));
        std::printf("ID3D11VideoDevice QI=%s\n", SUCCEEDED(hr) ? "OK" : "FAIL");
        std::printf("L2b D3D11 PROBE: %s\n", SUCCEEDED(hr) ? "PASS" : "FAIL");
        return SUCCEEDED(hr) ? 0 : 1;
    } catch (const std::exception& e) {
        std::printf("L2b D3D11 PROBE: FAIL - %s\n", e.what());
        return 1;
    }
}
