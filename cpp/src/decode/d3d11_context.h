// Shared D3D11 device used by decode, render and swap chain.
// C++ port of rust context.rs. One device + immediate context, multithread
// protected; decode and render share it under a caller-held lock.
#pragma once

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace wdy {

class D3d11Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

class D3d11Context {
public:
    // Creates a hardware device with VIDEO_SUPPORT + BGRA_SUPPORT.
    // adapter_spec: "vendor:device" hex (e.g. "1002:15bf"), or empty/"Auto"
    // for the default adapter. Reads WDY_DECODE_ADAPTER if adapter_spec empty.
    static std::unique_ptr<D3d11Context> create(std::string adapter_spec = "");

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }

    // Shared serialization point for the immediate context. Every call that
    // touches the immediate/video context must hold this lock.
    // Shared gate: decoder and renderer must serialize all immediate-context
    // calls through the SAME mutex (rust D3d11Context::gate).
    std::shared_ptr<std::mutex> gate() const { return gate_; }
    std::unique_lock<std::mutex> lock_device() { return std::unique_lock<std::mutex>(*gate_); }

    ~D3d11Context();
    D3d11Context(const D3d11Context&) = delete;
    D3d11Context& operator=(const D3d11Context&) = delete;
    // Returns a handle referring to the SAME device/context and gate (COM
    // AddRef + shared mutex), so renderer and decoder share one D3D11 device.
    std::unique_ptr<D3d11Context> clone() const;

    // Flush + IDXGIDevice3::Trim: hand freed driver allocations (released
    // decoder pools / renderer resources) back to the OS. Without Trim the
    // NVIDIA driver keeps freed allocations committed while the device lives.
    void trim_device();

    // Trim the process-wide shared device (if one was ever created).
    static bool trim_shared();

    // Serializes shared-device create/renderer/decoder setup, teardown and trim.
    // Multiple stages can open videos at once; a trim running concurrently with
    // a new renderer/decoder create crashed inside the NVIDIA driver.
    static std::mutex& lifecycle_mutex();

private:
    D3d11Context() = default;
    static std::unique_ptr<D3d11Context> build_device(const std::string& adapter_spec);
    static ComPtr<IDXGIAdapter> find_adapter(uint32_t vendor, uint32_t device);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    std::shared_ptr<std::mutex> gate_;
    bool owns_device_ = false;
    bool shared_ = false;
};

} // namespace wdy
