// Shared D3D11 device (C++ port of rust context.rs). Keep comments ASCII.
#include "decode/d3d11_context.h"
#include "env_util.h"
#include "native_stats.h"

#include <windows.h>
#include <cstdlib>
#include <cstdio>
#include <mutex>
#include <string>

namespace wdy {

namespace {
std::mutex g_shared_mu;
D3d11Context* g_shared_owner = nullptr; // owner ref only while clones exist
std::string g_shared_key;
std::atomic<int> g_shared_clones{0};
std::mutex g_lifecycle_mu;
} // namespace

std::mutex& D3d11Context::lifecycle_mutex() { return g_lifecycle_mu; }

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
    auto trim_str = [](std::string s) -> std::string {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return {};
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    adapter_spec = trim_str(adapter_spec);
    if (adapter_spec.empty() || adapter_spec == "Auto" || adapter_spec == "auto") adapter_spec.clear();

    // One process-wide device (DeviceHub): decode, renderers and the standby
    // preload all share the same ID3D11Device/context/gate. Freed pools are
    // reclaimed with IDXGIDevice3::Trim (see trim_device), so a shared device
    // does not accumulate stale pool commits. WDY_SHARED_DEVICE=0 opts out.
    const char* shared_env = std::getenv("WDY_SHARED_DEVICE");
    bool use_shared = !(shared_env && std::string(shared_env) == "0");
    if (use_shared) {
        std::lock_guard<std::mutex> lk(g_shared_mu);
        std::string key = adapter_spec.empty() ? std::string("auto") : adapter_spec;
        if (!g_shared_owner || g_shared_key != key) {
            auto replacement = build_device(key == "auto" ? std::string() : key);
            g_shared_key = key;
            delete g_shared_owner;
            g_shared_owner = replacement.release();
            g_shared_owner->shared_ = true;
        }
        return g_shared_owner->clone();
    }
    return build_device(adapter_spec);
}

std::unique_ptr<D3d11Context> D3d11Context::build_device(const std::string& adapter_spec) {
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
    // Renderer and decoder clones retain both the COM interfaces and this
    // gate. Count the device until the last user of the old adapter exits.
    struct DeviceGate final : std::mutex {
        DeviceGate() {
            bump_counter(stats().devices, stats().devices_peak, 1);
            stats().devices_created.fetch_add(1);
        }
        ~DeviceGate() { bump_counter(stats().devices, stats().devices_peak, -1); }
    };
    ctx->gate_ = std::make_shared<DeviceGate>();
    ctx->owns_device_ = true;
    return ctx;
}

void D3d11Context::trim_device() {
    if (!context_) return;
    std::lock_guard<std::mutex> lk(*gate_);
    context_->Flush();
    if (!device_) return;
    IDXGIDevice* dg = nullptr;
    if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&dg))) && dg) {
        IDXGIDevice3* dg3 = nullptr;
        if (SUCCEEDED(dg->QueryInterface(IID_PPV_ARGS(&dg3))) && dg3) {
            dg3->Trim();
            dg3->Release();
        }
        dg->Release();
    }
}

D3d11Context::~D3d11Context() {
    if (owns_device_) {
        return;
    }

    // A clone died; when the last player/renderer/decoder clone is gone,
    // release the process-wide device too. Each video open used to keep the
    // shared device (~100MB driver private) alive forever even at idle.
    if (!shared_) {
        return;
    }
    if (g_shared_clones.fetch_sub(1) != 1) {
        return;
    }

    D3d11Context* drop = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_shared_mu);
        if (g_shared_clones.load() == 0 && g_shared_owner && g_shared_owner != this) {
            drop = g_shared_owner;
            g_shared_owner = nullptr;
            g_shared_key.clear();
        }
    }
    delete drop;
}

std::unique_ptr<D3d11Context> D3d11Context::clone() const {
    auto c = std::unique_ptr<D3d11Context>(new D3d11Context());
    c->device_ = device_;
    c->context_ = context_;
    c->gate_ = gate_;
    c->shared_ = shared_;
    if (shared_) {
        g_shared_clones.fetch_add(1);
    }
    return c;
}

bool D3d11Context::trim_shared() {
    std::lock_guard<std::mutex> life(g_lifecycle_mu);
    std::unique_ptr<D3d11Context> ctx;
    {
        std::lock_guard<std::mutex> lk(g_shared_mu);
        if (!g_shared_owner) {
            return false;
        }
        ctx = g_shared_owner->clone();
    }
    ctx->trim_device();
    return true;
}

} // namespace wdy
