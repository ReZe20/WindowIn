// D3D11 renderer (C++ port of rust render/d3d11.rs). WinUI swapchain + video
// processor / NV12 shader presentation. Compile-verified; on-screen output
// must be validated via the C# host (F5) -- no GUI is launched here.
#pragma once

#include "decode/d3d11_context.h"
#include "render/shader_pipeline.h"
#include "render/fsr_pipeline.h"
#include "render/anime4k_chain.h"
#include "render/blit_pipeline.h"
#include "native_stats.h"

#include <d3d11.h>
#include <d3d11_1.h>
#include <memory>
#include <stdexcept>
#include <utility>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <mutex>
#include <unordered_map>

namespace wdy {

class RenderError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

struct SwapChainDesc1; // fwd (we build DXGI_SWAP_CHAIN_DESC1 inline)

// One D3D11 renderer bound to a swap chain.
class D3d11Renderer {
public:
    // Composition swap chain for WinUI SwapChainPanel.
    static D3d11Renderer create_for_composition(D3d11Context& d3d11,
        uint32_t width, uint32_t height, uint32_t source_width, uint32_t source_height,
        DXGI_RATIONAL frame_rate);

    // Plain HWND test window swap chain (for a headless-ish Win32 probe).
    static D3d11Renderer create_for_hwnd(D3d11Context& d3d11, HWND hwnd,
        uint32_t width, uint32_t height, uint32_t source_width, uint32_t source_height,
        DXGI_RATIONAL frame_rate);

    // Present one decoded frame (vsync). texture = ID3D11Texture2D*, slice = array index.
    bool render(ID3D11Texture2D* texture, uint32_t array_slice);
    bool render_no_wait(ID3D11Texture2D* texture, uint32_t array_slice);
    // Convert+draw one frame WITHOUT presenting (throughput probe / offscreen).
    void render_offscreen(ID3D11Texture2D* texture, uint32_t array_slice);

    void resize(uint32_t width, uint32_t height);
    // Drop cached input views (shader plane SRVs / video-processor input views).
    // They pin decoded texture slices; without clearing them a released
    // decoder pool stays alive until the cache wraps around.
    void release_input_views();
    // Flush + IDXGIDevice3::Trim: returns freed driver allocations (e.g. a
    // released D3D11VA surface pool) to the OS. Without Trim the NVIDIA driver
    // keeps freed texture-array commits until the device is destroyed.
    void trim_device_memory();
    void set_matrix_transform(float scale_x, float scale_y);
    void set_source_rect(int x, int y, int w, int h);   // zero w/h = full frame
    void set_dest_rect(int x, int y, int w, int h);
    void set_super_resolution(uint32_t mode, float scale);
    std::pair<uint32_t,uint32_t> output_size() const { return {output_width_, output_height_}; }
    // State getters (probes / host diagnostics).
    uint32_t adapter_vendor() const { return adapter_vendor_; }
    uint32_t sr_mode() const { return sr_mode_; }
    bool vendor_extension() const { return vendor_extension_; }
    bool has_shader_path() const { return shader_path_ != nullptr; }
    bool has_fsr() const { return fsr_ != nullptr; }
    bool has_anime4k() const { return anime4k_ != nullptr; }
    bool has_vsr_chain() const { return vsr_processor_ != nullptr; }
    std::pair<uint32_t,uint32_t> vsr_target_size() const { return {vsr_target_w_, vsr_target_h_}; }
    IDXGISwapChain1* swap_chain() const { return swap_chain_.Get(); }

    D3d11Renderer(const D3d11Renderer&) = delete;
    D3d11Renderer& operator=(const D3d11Renderer&) = delete;
    D3d11Renderer(D3d11Renderer&&) noexcept = default;
    D3d11Renderer& operator=(D3d11Renderer&&) noexcept = default;

private:
    D3d11Renderer() = default;
    static D3d11Renderer create_with_swap_chain(D3d11Context& d3d11, ComPtr<IDXGISwapChain1> sc,
        uint32_t width, uint32_t height, uint32_t source_width, uint32_t source_height,
        DXGI_RATIONAL frame_rate);

    bool render_with_present(ID3D11Texture2D* texture, uint32_t array_slice, int sync_interval);
    bool render_shader(ID3D11Texture2D* texture, uint32_t array_slice);
    bool render_sr(ID3D11Texture2D* texture, uint32_t array_slice);
    bool render_anime4k(ID3D11Texture2D* texture, uint32_t array_slice);
    void ensure_fsr_target(ID3D11Device* device, uint32_t w, uint32_t h);
    void render_video_processor(ID3D11Texture2D* texture, uint32_t array_slice);
    // Fixed-scale super resolution (sr_scale_ > 0): the SR target is always
    // crop * scale regardless of the viewport; the result is then blitted into
    // the aspect rect. Auto (sr_scale_ == 0) keeps the viewport-driven paths.
    std::pair<uint32_t, uint32_t> sr_target_size(uint32_t crop_w, uint32_t crop_h) const;
    void render_vsr(ID3D11Texture2D* texture, uint32_t array_slice);
    void ensure_vsr_chain(uint32_t target_w, uint32_t target_h, int kind);
    void apply_vsr_extension_on(ID3D11VideoProcessor* processor, int kind);
    void blit_target_to_viewport(ID3D11ShaderResourceView* srv);
    void clear_vsr_chain();
    // Driver VSR: NVIDIA RTX VSR (PPE stream extension) / Intel VSR (VPE
    // output+stream extension); recipes from mpv vf_d3d11vpp.c (rust
    // enable_vendor_vsr / apply_vsr_extension).
    int vendor_vsr_kind() const;
    void reset_video_processor();
    void enable_vendor_vsr(int kind);
    void apply_vsr_extension(int kind);
    bool present(uint32_t sync_interval);
    RECT aspect_dest_rect() const;
    void apply_aspect_dest_rect();
    void set_dest_rect_inner(const RECT* rect);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VideoDevice> video_device_;
    ComPtr<ID3D11VideoContext> video_context_;
    ComPtr<ID3D11VideoContext1> video_context1_; // vendor extension entry points
    std::shared_ptr<std::mutex> gate_;
    ComPtr<IDXGISwapChain1> swap_chain_;
    ComPtr<ID3D11Texture2D> back_buffer_;
    ComPtr<ID3D11RenderTargetView> render_target_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    ComPtr<ID3D11VideoProcessorOutputView> output_view_;
    std::unordered_map<uint64_t, ComPtr<ID3D11VideoProcessorInputView>> input_views_;

    std::unique_ptr<Nv12ShaderPipeline> shader_path_;
    std::unique_ptr<FsrPipeline> fsr_;
    std::unique_ptr<Anime4kChain> anime4k_;
    std::unique_ptr<BlitPipeline> blit_;
    // Vendor VSR at a fixed scale runs on its own target-sized processor chain
    // (the extension must live on a processor whose enumerator output matches
    // the intermediate texture).
    ComPtr<ID3D11VideoProcessorEnumerator> vsr_enumerator_;
    ComPtr<ID3D11VideoProcessor> vsr_processor_;
    ComPtr<ID3D11VideoProcessorOutputView> vsr_output_view_;
    ComPtr<ID3D11Texture2D> vsr_target_;
    ComPtr<ID3D11ShaderResourceView> vsr_target_srv_;
    std::unordered_map<uint64_t, ComPtr<ID3D11VideoProcessorInputView>> vsr_input_views_;
    uint32_t vsr_target_w_ = 0, vsr_target_h_ = 0;
    struct FsrTarget {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv;
        uint32_t width = 0, height = 0;
    };
    std::unique_ptr<FsrTarget> fsr_target_;
    ComPtr<ID3D11Buffer> fsr_buffer_;
    std::unordered_map<uint64_t, PlaneViews> shader_views_;
    ComPtr<ID3D11Buffer> crop_buffer_;

    CounterToken renderer_token_;
    uint32_t adapter_vendor_ = 0;
    uint32_t sr_mode_ = 0;
    bool vendor_extension_ = false; // driver VSR extension attached to processor_
    float sr_scale_ = 0.0f;
    bool want_shader_ = true;
    uint32_t output_width_ = 0, output_height_ = 0;
    uint32_t source_width_ = 0, source_height_ = 0;
    uint32_t aspect_width_ = 0, aspect_height_ = 0;
    bool has_source_rect_ = false;
    RECT source_rect_{};
    DXGI_RATIONAL frame_rate_{};
};

} // namespace wdy
