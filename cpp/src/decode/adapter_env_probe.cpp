// Proves how D3d11Context::create() sees WDY_DECODE_ADAPTER when the host sets
// it at RUNTIME via Environment.SetEnvironmentVariable (what the C# app does).
// std::getenv reads the CRT's _environ snapshot taken at load time and misses
// runtime changes; GetEnvironmentVariableW sees them.
#define NOMINMAX
#include "decode/d3d11_context.h"

#include <windows.h>
#include <dxgi.h>
#include <cstdio>

static unsigned adapter_vendor(ID3D11Device* device) {
    wdy::ComPtr<IDXGIDevice> dxgi;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) return 0;
    wdy::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi->GetAdapter(&adapter))) return 0;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc))) return 0;
    return desc.VendorId;
}

int main() {
    int fails = 0;
    // 1. Startup state: env unset -> default adapter.
    {
        auto ctx = wdy::D3d11Context::create();
        unsigned v = adapter_vendor(ctx->device());
        std::printf("startup: vendor=%04x\n", v);
    }
    // 2. Runtime SetEnvironmentVariable, exactly like AppSettingsViewModel does.
    //    Pick a vendor different from the default adapter when possible.
    const wchar_t* kTarget = L"1002:15bf";
    SetEnvironmentVariableW(L"WDY_DECODE_ADAPTER", kTarget);
    {
        auto ctx = wdy::D3d11Context::create();
        unsigned v = adapter_vendor(ctx->device());
        std::printf("after runtime SetEnvironmentVariable(%ls): vendor=%04x\n", kTarget, v);
        if (v != 0x1002) {
            std::printf("  FAIL: create() ignored the runtime env (CRT getenv snapshot)\n");
            ++fails;
        }
    }
    // 3. Clear again: must go back to default.
    SetEnvironmentVariableW(L"WDY_DECODE_ADAPTER", nullptr);
    {
        auto ctx = wdy::D3d11Context::create();
        unsigned v = adapter_vendor(ctx->device());
        std::printf("after clear: vendor=%04x\n", v);
        if (v == 0x1002) {
            std::printf("  FAIL: cleared env still selects AMD\n");
            ++fails;
        }
    }
    std::printf("L2d ADAPTER ENV PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
