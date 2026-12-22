#define NOMINMAX
// D3D11 renderer implementation. Keep comments ASCII.
#include "render/d3d11_renderer.h"
#include "native_log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>

namespace wdy {
namespace {

ComPtr<IDXGIFactory2> factory_for_device(ID3D11Device* device) {
    ComPtr<IDXGIDevice> dxgi;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) throw RenderError("IDXGIDevice QI failed");
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgi->GetAdapter(&adapter))) throw RenderError("GetAdapter failed");
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) throw RenderError("IDXGIFactory2 QI failed");
    return factory;
}

uint32_t vendor_of_device(ID3D11Device* device) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
        SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc)))
        return desc.VendorId;
    return 0;
}

DXGI_SWAP_CHAIN_DESC1 base_desc(uint32_t w, uint32_t h, DXGI_ALPHA_MODE alpha) {
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = std::max(1u, w); d.Height = std::max(1u, h);
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.Stereo = FALSE;
    d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_STRETCH;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.AlphaMode = alpha;
    d.Flags = 0;
    return d;
}

ComPtr<ID3D11VideoProcessorEnumerator> create_enumerator(
    ID3D11VideoDevice* vd, uint32_t ow, uint32_t oh, uint32_t sw, uint32_t sh, DXGI_RATIONAL fps) {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputFrameRate = fps;
    desc.InputWidth = std::max(1u, sw); desc.InputHeight = std::max(1u, sh);
    desc.OutputFrameRate = fps;
    desc.OutputWidth = std::max(1u, ow); desc.OutputHeight = std::max(1u, oh);
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> e;
    if (FAILED(vd->CreateVideoProcessorEnumerator(&desc, &e)))
        throw RenderError("CreateVideoProcessorEnumerator failed");
    return e;
}

ComPtr<ID3D11VideoProcessorOutputView> create_output_view(
    ID3D11VideoDevice* vd, ID3D11VideoProcessorEnumerator* e, ID3D11Texture2D* back) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipSlice = 0;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    if (FAILED(vd->CreateVideoProcessorOutputView(back, e, &desc, &view)))
        throw RenderError("CreateVideoProcessorOutputView failed");
    return view;
}

} // namespace

D3d11Renderer D3d11Renderer::create_for_composition(D3d11Context& d3d11,
    uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, DXGI_RATIONAL fps) {
    auto desc = base_desc(w, h, DXGI_ALPHA_MODE_PREMULTIPLIED);
    auto factory = factory_for_device(d3d11.device());
    ComPtr<IDXGISwapChain1> sc;
    if (FAILED(factory->CreateSwapChainForComposition(d3d11.device(), &desc, nullptr, &sc)))
        throw RenderError("CreateSwapChainForComposition failed");
    return create_with_swap_chain(d3d11, sc, w, h, sw, sh, fps);
}

D3d11Renderer D3d11Renderer::create_for_hwnd(D3d11Context& d3d11, HWND hwnd,
    uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, DXGI_RATIONAL fps) {
    auto desc = base_desc(w, h, DXGI_ALPHA_MODE_IGNORE);
    auto factory = factory_for_device(d3d11.device());
    ComPtr<IDXGISwapChain1> sc;
    if (FAILED(factory->CreateSwapChainForHwnd(d3d11.device(), hwnd, &desc, nullptr, nullptr, &sc)))
        throw RenderError("CreateSwapChainForHwnd failed");
    return create_with_swap_chain(d3d11, sc, w, h, sw, sh, fps);
}

D3d11Renderer D3d11Renderer::create_with_swap_chain(D3d11Context& d3d11,
    ComPtr<IDXGISwapChain1> sc, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, DXGI_RATIONAL fps) {
    D3d11Renderer r;
    r.device_ = d3d11.device();
    r.context_ = d3d11.context();
    r.gate_ = d3d11.gate(); // SHARED with decoder: serialize immediate-context calls
    r.swap_chain_ = sc;
    r.output_width_ = std::max(1u, w);
    r.output_height_ = std::max(1u, h);
    r.source_width_ = sw; r.source_height_ = sh;
    r.aspect_width_ = sw; r.aspect_height_ = sh;
    r.frame_rate_ = fps;

    if (FAILED(r.device_->QueryInterface(IID_PPV_ARGS(&r.video_device_))))
        throw RenderError("ID3D11VideoDevice QI failed");
    if (FAILED(r.context_->QueryInterface(IID_PPV_ARGS(&r.video_context_))))
        throw RenderError("ID3D11VideoContext QI failed");
    if (SUCCEEDED(r.video_context_.As(&r.video_context1_))) {
        // present on Win10+; only the vendor VSR path needs it
    }

    if (FAILED(r.swap_chain_->GetBuffer(0, IID_PPV_ARGS(&r.back_buffer_))))
        throw RenderError("swapchain GetBuffer failed");
    if (FAILED(r.device_->CreateRenderTargetView(r.back_buffer_.Get(), nullptr, &r.render_target_)))
        throw RenderError("CreateRenderTargetView failed");

    r.enumerator_ = create_enumerator(r.video_device_.Get(), r.output_width_, r.output_height_,
                                       sw, sh, fps);
    if (FAILED(r.video_device_->CreateVideoProcessor(r.enumerator_.Get(), 0, &r.processor_)))
        throw RenderError("CreateVideoProcessor failed");
    r.video_context_->VideoProcessorSetStreamFrameFormat(
        r.processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    // NOTE: do NOT set alpha-fill BACKGROUND with zero alpha (780M magenta bug).
    r.output_view_ = create_output_view(r.video_device_.Get(), r.enumerator_.Get(), r.back_buffer_.Get());

    r.renderer_token_ = CounterToken(&stats().renderers);
    r.adapter_vendor_ = vendor_of_device(r.device_.Get());
    const char* path = std::getenv("WDY_RENDER_PATH");
    r.want_shader_ = !(path && std::string(path) == "vp");

    if (r.want_shader_) {
        try {
            r.shader_path_ = std::make_unique<Nv12ShaderPipeline>(
                Nv12ShaderPipeline::create(r.device_.Get()));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "shader path unavailable, using video processor: %s\n", e.what());
        }
    }
    std::fprintf(stderr, "render path: %s (vendor %04x)\n",
                 r.shader_path_ ? "shader" : "video processor", r.adapter_vendor_);

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 16; cb.Usage = D3D11_USAGE_DEFAULT; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(r.device_->CreateBuffer(&cb, nullptr, &r.crop_buffer_)))
        throw RenderError("CreateBuffer(crop) failed");
    if (FAILED(r.device_->CreateBuffer(&cb, nullptr, &r.fsr_buffer_)))
        throw RenderError("CreateBuffer(fsr) failed");
    r.apply_aspect_dest_rect();
    return r;
}

RECT D3d11Renderer::aspect_dest_rect() const {
    double sw = std::max(1u, aspect_width_), sh = std::max(1u, aspect_height_);
    double ow = output_width_, oh = output_height_;
    double scale = std::min(ow / sw, oh / sh);
    long w = std::max(1.0, std::round(sw * scale));
    long h = std::max(1.0, std::round(sh * scale));
    long left = ((long)output_width_ - w) / 2;
    long top = ((long)output_height_ - h) / 2;
    return RECT{left, top, left + w, top + h};
}

void D3d11Renderer::set_dest_rect_inner(const RECT* rect) {
    video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, rect ? TRUE : FALSE, rect);
}
void D3d11Renderer::apply_aspect_dest_rect() {
    if (source_width_ && source_height_) {
        RECT r = aspect_dest_rect();
        set_dest_rect_inner(&r);
    }
}
void D3d11Renderer::set_source_rect(int x, int y, int w, int h) {
    // Called from the UI thread (C# set_content_rect) while the render thread
    // is inside render_with_present; ALL immediate-context calls must hold the
    // shared gate (rust does the same). Missing this races the D3D11 context
    // and hangs playback at 100% CPU.
    std::lock_guard<std::mutex> lk(*gate_);
    bool want_rect = w > 0 && h > 0;
    // Clamp to the coded frame; a bad rect from the host must never produce a
    // negative/oversized source rectangle.
    if (want_rect) {
        int cx = std::max(0, x), cy = std::max(0, y);
        int max_w = (int)std::max(1u, source_width_) - cx;
        int max_h = (int)std::max(1u, source_height_) - cy;
        if (max_w <= 0 || max_h <= 0) want_rect = false;
        else { w = std::min(w, max_w); h = std::min(h, max_h); }
        if (want_rect) source_rect_ = RECT{cx, cy, cx + w, cy + h};
    }
    // Deduplicate: the host pushes the same crop every tick; re-issuing the
    // video-processor rect is expensive and pointless.
    bool had = has_source_rect_;
    RECT prev = source_rect_;
    has_source_rect_ = want_rect;
    uint32_t cw = want_rect ? (uint32_t)w : source_width_;
    uint32_t ch = want_rect ? (uint32_t)h : source_height_;
    bool changed = (had != want_rect) ||
                   (want_rect && (prev.left != source_rect_.left || prev.top != source_rect_.top ||
                                  prev.right != source_rect_.right || prev.bottom != source_rect_.bottom)) ||
                   (aspect_width_ != std::max(1u, cw)) || (aspect_height_ != std::max(1u, ch));
    if (!changed) return;
    aspect_width_ = std::max(1u, cw); aspect_height_ = std::max(1u, ch);
    RECT* p = has_source_rect_ ? &source_rect_ : nullptr;
    video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, has_source_rect_ ? TRUE : FALSE, p);
    apply_aspect_dest_rect();
}
void D3d11Renderer::set_dest_rect(int x, int y, int w, int h) {
    std::lock_guard<std::mutex> lk(*gate_);
    RECT r{x, y, x + w, y + h};
    set_dest_rect_inner(w > 0 && h > 0 ? &r : nullptr);
}

void D3d11Renderer::release_input_views() {
    std::lock_guard<std::mutex> lk(*gate_);
    // Unbind first: the immediate context keeps references to the SRVs
    // currently bound in PS slots, and that pins the decoder's texture array
    // (the whole D3D11VA pool stays committed until device teardown).
    if (context_) {
        ID3D11ShaderResourceView* null_srvs[2] = { nullptr, nullptr };
        context_->PSSetShaderResources(0, 2, null_srvs);
    }
    input_views_.clear();
    shader_views_.clear();
    vsr_input_views_.clear();
}

void D3d11Renderer::trim_device_memory() {
    std::lock_guard<std::mutex> lk(*gate_);
    if (context_) context_->Flush();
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

void D3d11Renderer::resize(uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lk(*gate_);
    w = std::max(1u, w); h = std::max(1u, h);
    if (w == output_width_ && h == output_height_) return;
    output_view_.Reset(); back_buffer_.Reset(); render_target_.Reset();
    input_views_.clear();
    if (FAILED(swap_chain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0)))
        throw RenderError("ResizeBuffers failed");
    if (FAILED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer_))))
        throw RenderError("GetBuffer after resize failed");
    if (FAILED(device_->CreateRenderTargetView(back_buffer_.Get(), nullptr, &render_target_)))
        throw RenderError("CreateRenderTargetView after resize failed");
    enumerator_ = create_enumerator(video_device_.Get(), w, h, source_width_, source_height_, frame_rate_);
    if (FAILED(video_device_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_)))
        throw RenderError("CreateVideoProcessor after resize failed");
    video_context_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    output_view_ = create_output_view(video_device_.Get(), enumerator_.Get(), back_buffer_.Get());
    output_width_ = w; output_height_ = h;
    // Replay source rect on the new processor.
    if (has_source_rect_)
        video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &source_rect_);
    // A rebuilt processor loses any driver VSR extension: re-attach it when
    // the current mode is a vendor VSR on its own vendor.
    vendor_extension_ = false;
    if (int kind = vendor_vsr_kind()) {
        try {
            if (sr_scale_ > 0.0f) {
                // Fixed scale: the vsr chain does not depend on the viewport;
                // rebuild only if it is missing (e.g. first resize after open).
                if (!vsr_processor_) {
                    uint32_t cw = source_width_, ch = source_height_;
                    if (has_source_rect_) {
                        cw = (uint32_t)std::max(1L, source_rect_.right - source_rect_.left);
                        ch = (uint32_t)std::max(1L, source_rect_.bottom - source_rect_.top);
                    }
                    auto want = sr_target_size(cw, ch);
                    ensure_vsr_chain(want.first, want.second, kind);
                }
                vendor_extension_ = true;
            } else {
                apply_vsr_extension(kind);
                vendor_extension_ = true;
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "resize: vendor VSR re-attach failed: %s\n", e.what());
            native_log("resize vendor VSR re-attach failed: %s", e.what());
        }
    }
    apply_aspect_dest_rect();
    {
        RECT dr = aspect_dest_rect();
        int dw = (int)(dr.right - dr.left), dh = (int)(dr.bottom - dr.top);
        bool down = dw < (int)source_width_ || dh < (int)source_height_;
        native_log("resize out=%ux%u src=%ux%u ext=%d dest=%dx%d %s",
                   w, h, source_width_, source_height_, (int)vendor_extension_,
                   dw, dh, down ? "downscale" : "upscale");
    }
}

void D3d11Renderer::set_matrix_transform(float sx, float sy) {
    if (!(sx > 0.0f)) sx = 1.0f;
    if (!(sy > 0.0f)) sy = 1.0f;
    ComPtr<IDXGISwapChain2> sc2;
    if (FAILED(swap_chain_->QueryInterface(IID_PPV_ARGS(&sc2)))) return;
    DXGI_MATRIX_3X2_F m{};
    m._11 = 1.0f / sx; m._22 = 1.0f / sy;
    sc2->SetMatrixTransform(&m);
}

int D3d11Renderer::vendor_vsr_kind() const {
    // 0x10DE NVIDIA, 0x8086 Intel. A vendor VSR request on the wrong vendor
    // degrades to FSR instead of silently doing nothing.
    if (sr_mode_ == 2 && adapter_vendor_ == 0x10DE) return 2;
    if (sr_mode_ == 3 && adapter_vendor_ == 0x8086) return 3;
    return 0;
}

void D3d11Renderer::reset_video_processor() {
    // Rebuild the processor: clearing a vendor extension requires a fresh
    // processor, and the frame format / source rect must be replayed on it.
    ComPtr<ID3D11VideoProcessor> processor;
    if (FAILED(video_device_->CreateVideoProcessor(enumerator_.Get(), 0, &processor)))
        throw RenderError("CreateVideoProcessor(reset) failed");
    video_context_->VideoProcessorSetStreamFrameFormat(
        processor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    if (has_source_rect_)
        video_context_->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &source_rect_);
    processor_ = processor;
    vendor_extension_ = false;
    apply_aspect_dest_rect();
}

void D3d11Renderer::apply_vsr_extension_on(ID3D11VideoProcessor* processor, int kind) {
    if (!video_context1_) throw RenderError("ID3D11VideoContext1 unavailable");
    if (kind == 2) {
        // NVIDIA RTX VSR via the PPE stream extension: {1, 2, 1}.
        uint32_t ext[3] = {1, 2, 1};
        static const GUID kGuid = {0xd43ce1b3, 0x1f4b, 0x48ac,
                                   {0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7}};
        HRESULT hr = video_context1_->VideoProcessorSetStreamExtension(
            processor, 0, &kGuid, (UINT)sizeof(ext), ext);
        if (FAILED(hr)) {
            char msg[80];
            std::snprintf(msg, sizeof(msg), "NVIDIA VSR extension: 0x%08X", (unsigned)hr);
            throw RenderError(msg);
        }
    } else if (kind == 3) {
        // Intel VSR via the VPE output/stream extension (function, param*).
        struct IntelVpeExt { uint32_t function; const void* param; };
        static const GUID kGuid = {0xedd1d4b9, 0x8659, 0x4cbc,
                                   {0xa4, 0xd6, 0x98, 0x31, 0xa2, 0x16, 0x3a, 0xc3}};
        uint32_t version = 3, mode = 1, scaling = 2;
        IntelVpeExt ext_version{0x1, &version};
        IntelVpeExt ext_mode{0x20, &mode};
        IntelVpeExt ext_scaling{0x37, &scaling};
        const UINT size = (UINT)sizeof(IntelVpeExt);
        HRESULT hr = video_context1_->VideoProcessorSetOutputExtension(
            processor, &kGuid, size, &ext_version);
        if (FAILED(hr)) throw RenderError("Intel VSR extension (version) failed");
        hr = video_context1_->VideoProcessorSetOutputExtension(
            processor, &kGuid, size, &ext_mode);
        if (FAILED(hr)) throw RenderError("Intel VSR extension (mode) failed");
        hr = video_context1_->VideoProcessorSetStreamExtension(
            processor, 0, &kGuid, size, &ext_scaling);
        if (FAILED(hr)) throw RenderError("Intel VSR extension (scaling) failed");
    }
}

void D3d11Renderer::apply_vsr_extension(int kind) {
    apply_vsr_extension_on(processor_.Get(), kind);
}

void D3d11Renderer::enable_vendor_vsr(int kind) {
    reset_video_processor();
    apply_vsr_extension(kind);
    vendor_extension_ = true;
}

std::pair<uint32_t, uint32_t> D3d11Renderer::sr_target_size(uint32_t crop_w, uint32_t crop_h) const {
    if (sr_scale_ > 0.0f) {
        // Fixed scale: independent of the viewport.
        uint32_t tw = (uint32_t)std::lround((double)crop_w * sr_scale_);
        uint32_t th = (uint32_t)std::lround((double)crop_h * sr_scale_);
        return {std::min(std::max(1u, tw), 7680u), std::min(std::max(1u, th), 4320u)};
    }
    RECT r = aspect_dest_rect();
    return {(uint32_t)std::max(1L, r.right - r.left), (uint32_t)std::max(1L, r.bottom - r.top)};
}

void D3d11Renderer::clear_vsr_chain() {
    vsr_processor_.Reset();
    vsr_enumerator_.Reset();
    vsr_output_view_.Reset();
    vsr_target_.Reset();
    vsr_target_srv_.Reset();
    vsr_input_views_.clear();
    vsr_target_w_ = vsr_target_h_ = 0;
}

void D3d11Renderer::ensure_vsr_chain(uint32_t target_w, uint32_t target_h, int kind) {
    clear_vsr_chain();
    vsr_enumerator_ = create_enumerator(video_device_.Get(), target_w, target_h,
                                        source_width_, source_height_, frame_rate_);
    if (FAILED(video_device_->CreateVideoProcessor(vsr_enumerator_.Get(), 0, &vsr_processor_)))
        throw RenderError("CreateVideoProcessor(vsr) failed");
    video_context_->VideoProcessorSetStreamFrameFormat(
        vsr_processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    if (has_source_rect_)
        video_context_->VideoProcessorSetStreamSourceRect(vsr_processor_.Get(), 0, TRUE, &source_rect_);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = target_w; td.Height = target_h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &vsr_target_)))
        throw RenderError("CreateTexture2D(vsr target) failed");
    if (FAILED(device_->CreateShaderResourceView(vsr_target_.Get(), nullptr, &vsr_target_srv_)))
        throw RenderError("CreateShaderResourceView(vsr target) failed");

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    if (FAILED(video_device_->CreateVideoProcessorOutputView(
            vsr_target_.Get(), vsr_enumerator_.Get(), &ovd, &vsr_output_view_)))
        throw RenderError("CreateVideoProcessorOutputView(vsr) failed");

    apply_vsr_extension_on(vsr_processor_.Get(), kind);
    vsr_target_w_ = target_w; vsr_target_h_ = target_h;
    native_log("vsr chain target=%ux%u kind=%d", target_w, target_h, kind);
}

void D3d11Renderer::blit_target_to_viewport(ID3D11ShaderResourceView* srv) {
    if (!blit_) blit_ = std::make_unique<BlitPipeline>(BlitPipeline::create(device_.Get()));
    const float clear[4] = {0, 0, 0, 0};
    context_->ClearRenderTargetView(render_target_.Get(), clear);
    RECT rect = aspect_dest_rect();
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = (float)rect.left; vp.TopLeftY = (float)rect.top;
    vp.Width = (float)std::max(1L, rect.right - rect.left);
    vp.Height = (float)std::max(1L, rect.bottom - rect.top);
    vp.MaxDepth = 1;
    blit_->render(context_.Get(), render_target_.Get(), srv, vp);
}

void D3d11Renderer::render_vsr(ID3D11Texture2D* texture, uint32_t array_slice) {
    // Fixed-scale vendor VSR: VP (with the driver extension) upscales the crop
    // to crop*scale on its own chain, then a blit fits that into the viewport.
    uint32_t crop_w = source_width_, crop_h = source_height_;
    if (has_source_rect_) {
        crop_w = (uint32_t)std::max(1L, source_rect_.right - source_rect_.left);
        crop_h = (uint32_t)std::max(1L, source_rect_.bottom - source_rect_.top);
    }
    auto want = sr_target_size(crop_w, crop_h);
    if (!vsr_processor_ || vsr_target_w_ != want.first || vsr_target_h_ != want.second) {
        int kind = vendor_vsr_kind();
        if (kind == 0) return;
        ensure_vsr_chain(want.first, want.second, kind);
    }
    if (has_source_rect_)
        video_context_->VideoProcessorSetStreamSourceRect(vsr_processor_.Get(), 0, TRUE, &source_rect_);
    else
        video_context_->VideoProcessorSetStreamSourceRect(vsr_processor_.Get(), 0, FALSE, nullptr);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.ArraySlice = array_slice;
    uint64_t key = ((uint64_t)(uintptr_t)texture << 32) | array_slice;
    ComPtr<ID3D11VideoProcessorInputView> view;
    auto it = vsr_input_views_.find(key);
    if (it != vsr_input_views_.end()) view = it->second;
    else {
        if (FAILED(video_device_->CreateVideoProcessorInputView(
                texture, vsr_enumerator_.Get(), &ivd, &view)))
            throw RenderError("CreateVideoProcessorInputView(vsr) failed");
        if (vsr_input_views_.size() >= 24) vsr_input_views_.clear();
        vsr_input_views_[key] = view;
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = view.Get();
    HRESULT hr = video_context_->VideoProcessorBlt(
        vsr_processor_.Get(), vsr_output_view_.Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        native_log("VideoProcessorBlt(vsr) failed hr=0x%08X", (unsigned)hr);
        throw RenderError("VideoProcessorBlt(vsr) failed");
    }
    blit_target_to_viewport(vsr_target_srv_.Get());
}

void D3d11Renderer::set_super_resolution(uint32_t mode, float scale) {
    std::lock_guard<std::mutex> lk(*gate_);
    sr_scale_ = scale > 0.0f ? std::min(std::max(scale, 1.0f), 4.0f) : 0.0f;
    // Mode mapping (rust set_super_resolution):
    //   0 off, 1 FSR 1.0, 2 NVIDIA RTX VSR, 3 Intel VSR, 4 Anime4K efficiency,
    //   5 Anime4K quality. Vendor VSR only takes the driver path on its own
    //   vendor; otherwise modes 2/3 degrade to FSR (and 2/3 never touch
    //   Anime4K).
    uint32_t next_mode = mode;
    int vendor_vsr = 0;
    if (mode == 2 && adapter_vendor_ == 0x10DE) vendor_vsr = 2;
    else if (mode == 3 && adapter_vendor_ == 0x8086) vendor_vsr = 3;
    const bool fsr_wanted = mode == 1 || ((mode == 2 || mode == 3) && vendor_vsr == 0);
    const bool want_shader = vendor_vsr == 0;

    // A real vendor VSR request runs through the video processor (the driver
    // extension attaches there), so the frame-pool shader path must go away.
    try {
        if (want_shader && !shader_path_) {
            shader_path_ = std::make_unique<Nv12ShaderPipeline>(
                Nv12ShaderPipeline::create(device_.Get()));
        } else if (!want_shader) {
            shader_path_.reset();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "shader path unavailable: %s\n", e.what());
        shader_path_.reset();
    }

    try {
        if (fsr_wanted && !fsr_) {
            fsr_ = std::make_unique<FsrPipeline>(FsrPipeline::create(device_.Get()));
            std::fprintf(stderr, "render path: FSR 1.0 (EASU + RCAS)\n");
        } else if (!fsr_wanted && fsr_) {
            fsr_.reset();
            fsr_target_.reset();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fsr unavailable: %s\n", e.what());
        fsr_.reset();
        fsr_target_.reset();
    }

    try {
        const PassDef* table = nullptr; size_t count = 0;
        if (mode == 4) { table = EFFICIENCY; count = EFFICIENCY_COUNT; }
        else if (mode == 5) { table = QUALITY; count = QUALITY_COUNT; }
        if (table) {
            if (!anime4k_) anime4k_ = std::make_unique<Anime4kChain>(
                Anime4kChain::create(device_.Get(), table, count));
            std::fprintf(stderr, "render path: Anime4K %s (%zu passes)\n",
                         mode == 4 ? "efficiency" : "quality", count);
        } else if (anime4k_) {
            anime4k_.reset();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "anime4k unavailable: %s\n", e.what());
        anime4k_.reset();
    }

    sr_mode_ = mode;
    if (vendor_vsr) {
        try {
            if (sr_scale_ > 0.0f) {
                // Fixed scale: the SR target is crop*scale regardless of the
                // viewport, so the VP chain (and the extension on it) is built
                // at target size and the result is blitted into the aspect rect.
                uint32_t cw = source_width_, ch = source_height_;
                if (has_source_rect_) {
                    cw = (uint32_t)std::max(1L, source_rect_.right - source_rect_.left);
                    ch = (uint32_t)std::max(1L, source_rect_.bottom - source_rect_.top);
                }
                auto want = sr_target_size(cw, ch);
                // Reuse the chain when the target size is unchanged: C# toggles
                // nvidia-vsr/off on every stage handoff and rebuilding an 8MB
                // target + processor each time churned the GPU.
                if (!vsr_processor_ || vsr_target_w_ != want.first || vsr_target_h_ != want.second)
                    ensure_vsr_chain(want.first, want.second, vendor_vsr);
                reset_video_processor(); // drop any extension left on the viewport processor
                vendor_extension_ = true;
                std::fprintf(stderr, "super resolution: %s VSR extension enabled (fixed %.2fx target %ux%u)\n",
                             vendor_vsr == 2 ? "NVIDIA" : "Intel", sr_scale_, want.first, want.second);
            } else {
                clear_vsr_chain();
                enable_vendor_vsr(vendor_vsr);
                std::fprintf(stderr, "super resolution: %s VSR extension enabled\n",
                             vendor_vsr == 2 ? "NVIDIA" : "Intel");
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "super resolution: vendor VSR failed: %s\n", e.what());
            native_log("sr vendor VSR failed: %s", e.what());
            next_mode = mode; // keep mode; plain video processor output remains
        }
    } else if (vendor_extension_) {
        try {
            reset_video_processor();
            clear_vsr_chain();
            std::fprintf(stderr, "super resolution: vendor VSR extension cleared\n");
        } catch (const std::exception& e) {
            std::fprintf(stderr, "super resolution: vendor VSR clear failed: %s\n", e.what());
        }
    }
    if (!want_shader) std::fprintf(stderr, "render path: video processor\n");
    std::fprintf(stderr, "super resolution mode=%u scale=%.2f\n", next_mode, scale);
    {
        RECT dr = aspect_dest_rect();
        int dw = (int)(dr.right - dr.left), dh = (int)(dr.bottom - dr.top);
        bool down = dw < (int)source_width_ || dh < (int)source_height_;
        const bool fixed_scale = sr_scale_ > 0.0f;
        const char* scale_dir = fixed_scale ? "fixed-scale" : (down ? "downscale" : "upscale");
        const char* vsr_effect = fixed_scale
            ? (vendor_extension_ ? "vsr active (target=crop*scale)" : "vsr inactive")
            : ((vendor_extension_ && !down) ? "vsr active" : "vsr inactive");
        native_log("sr mode=%u vendor=%04x ext=%d scale=%.2f src=%ux%u out=%ux%u dest=%dx%d %s %s",
                   next_mode, adapter_vendor_, (int)vendor_extension_, sr_scale_,
                   source_width_, source_height_, output_width_, output_height_,
                   dw, dh, scale_dir, vsr_effect);
    }
}

bool D3d11Renderer::render_shader(ID3D11Texture2D* texture, uint32_t array_slice) {
    if (!shader_path_) return false;
    uint64_t key = ((uint64_t)(uintptr_t)texture << 32) | array_slice;
    PlaneViews views;
    auto it = shader_views_.find(key);
    if (it != shader_views_.end()) {
        views = it->second;
    } else {
        try {
            views = shader_path_->prepare_planes(device_.Get(), context_.Get(), texture, array_slice);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "shader path disabled for this source: %s\n", e.what());
            shader_path_.reset();
            return false;
        }
        if (shader_views_.size() >= 24) shader_views_.clear();
        shader_views_[key] = views;
    }
    RECT r = aspect_dest_rect();
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = (float)r.left; vp.TopLeftY = (float)r.top;
    vp.Width = (float)std::max(1L, r.right - r.left);
    vp.Height = (float)std::max(1L, r.bottom - r.top);
    vp.MinDepth = 0; vp.MaxDepth = 1;
    int cx=0, cy=0, cw=0, ch=0;
    if (has_source_rect_) { cx=source_rect_.left; cy=source_rect_.top; cw=source_rect_.right-source_rect_.left; ch=source_rect_.bottom-source_rect_.top; }
    shader_path_->render(context_.Get(), render_target_.Get(), views, vp, cx, cy, cw, ch);
    return true;
}

void D3d11Renderer::ensure_fsr_target(ID3D11Device* device, uint32_t w, uint32_t h) {
    if (fsr_target_ && fsr_target_->width == w && fsr_target_->height == h) return;
    auto target = std::make_unique<FsrTarget>();
    target->width = std::max(1u, w); target->height = std::max(1u, h);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = target->width; td.Height = target->height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &target->texture)))
        throw RenderError("CreateTexture2D(fsr target) failed");
    if (FAILED(device->CreateShaderResourceView(target->texture.Get(), nullptr, &target->srv)))
        throw RenderError("CreateShaderResourceView(fsr target) failed");
    if (FAILED(device->CreateRenderTargetView(target->texture.Get(), nullptr, &target->rtv)))
        throw RenderError("CreateRenderTargetView(fsr target) failed");
    fsr_target_ = std::move(target);
}

bool D3d11Renderer::render_sr(ID3D11Texture2D* texture, uint32_t array_slice) {
    if (!fsr_) return false;
    if (!shader_path_) {
        try { shader_path_ = std::make_unique<Nv12ShaderPipeline>(Nv12ShaderPipeline::create(device_.Get())); }
        catch (...) { fsr_.reset(); return false; }
    }
    // Plane views (same cache as the shader path).
    uint64_t key = ((uint64_t)(uintptr_t)texture << 32) | array_slice;
    PlaneViews views;
    auto it = shader_views_.find(key);
    if (it != shader_views_.end()) views = it->second;
    else {
        try { views = shader_path_->prepare_planes(device_.Get(), context_.Get(), texture, array_slice); }
        catch (const std::exception& e) {
            std::fprintf(stderr, "fsr disabled for this source: %s\n", e.what());
            fsr_.reset(); return false;
        }
        if (shader_views_.size() >= 24) shader_views_.clear();
        shader_views_[key] = views;
    }
    uint32_t tex_w = std::max(1u, views.width), tex_h = std::max(1u, views.height);
    uint32_t crop_w = has_source_rect_
        ? (uint32_t)std::max(1L, source_rect_.right - source_rect_.left) : tex_w;
    uint32_t crop_h = has_source_rect_
        ? (uint32_t)std::max(1L, source_rect_.bottom - source_rect_.top) : tex_h;
    crop_w = std::max(1u, crop_w); crop_h = std::max(1u, crop_h);

    RECT rect = aspect_dest_rect();
    uint32_t rect_w = (uint32_t)std::max(1L, rect.right - rect.left);
    uint32_t rect_h = (uint32_t)std::max(1L, rect.bottom - rect.top);
    bool force = std::getenv("WDY_SR_FORCE") != nullptr;
    const bool fixed_scale = sr_scale_ > 0.0f;
    // Fixed scale always super-resolves (target = crop*scale, then fitted to
    // the viewport); auto only when the viewport actually upscales.
    if (!force && !fixed_scale && (rect_w <= crop_w || rect_h <= crop_h)) return false;

    uint32_t target_w = rect_w, target_h = rect_h;
    if (sr_scale_ > 0.0f) {
        target_w = (uint32_t)std::lround((double)crop_w * sr_scale_);
        target_h = (uint32_t)std::lround((double)crop_h * sr_scale_);
    }
    target_w = std::min(std::max(1u, target_w), 7680u);
    target_h = std::min(std::max(1u, target_h), 4320u);
    ensure_fsr_target(device_.Get(), target_w, target_h);
    const FsrPipeline& fsr = *fsr_;
    FsrTarget& target = *fsr_target_;

    // Crop cbuffer (b0) + Fsr cbuffer (b1).
    float crop_const[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    if (has_source_rect_ && source_rect_.right > source_rect_.left && source_rect_.bottom > source_rect_.top) {
        crop_const[0] = (float)(source_rect_.right - source_rect_.left) / (float)tex_w;
        crop_const[1] = (float)(source_rect_.bottom - source_rect_.top) / (float)tex_h;
        crop_const[2] = (float)source_rect_.left / (float)tex_w;
        crop_const[3] = (float)source_rect_.top / (float)tex_h;
    }
    float fsr_const[4] = {(float)tex_w, (float)tex_h, (float)target_w, (float)target_h};
    context_->UpdateSubresource(crop_buffer_.Get(), 0, nullptr, crop_const, 0, 0);
    context_->UpdateSubresource(fsr_buffer_.Get(), 0, nullptr, fsr_const, 0, 0);

    // Pass 1: EASU NV12 -> target.
    D3D11_VIEWPORT tvp{};
    tvp.Width = (float)target_w; tvp.Height = (float)target_h; tvp.MaxDepth = 1;
    context_->OMSetRenderTargets(1, target.rtv.GetAddressOf(), nullptr);
    context_->RSSetViewports(1, &tvp);
    context_->VSSetShader(fsr.vertex(), nullptr, 0);
    context_->PSSetShader(fsr.easu(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = {views.luma.Get(), views.chroma.Get()};
    context_->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState* samp = fsr.sampler();
    context_->PSSetSamplers(0, 1, &samp);
    ID3D11Buffer* cbs[2] = {crop_buffer_.Get(), fsr_buffer_.Get()};
    context_->PSSetConstantBuffers(0, 2, cbs);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
    context_->PSSetShaderResources(0, 2, none);

    // Pass 2: RCAS target -> swap-chain rect (letterbox transparent).
    D3D11_VIEWPORT rvp{};
    rvp.TopLeftX = (float)rect.left; rvp.TopLeftY = (float)rect.top;
    rvp.Width = (float)rect_w; rvp.Height = (float)rect_h; rvp.MaxDepth = 1;
    context_->OMSetRenderTargets(1, render_target_.GetAddressOf(), nullptr);
    const float clear[4] = {0,0,0,0};
    context_->ClearRenderTargetView(render_target_.Get(), clear);
    context_->RSSetViewports(1, &rvp);
    context_->PSSetShader(fsr.rcas(), nullptr, 0);
    ID3D11ShaderResourceView* in[1] = {target.srv.Get()};
    context_->PSSetShaderResources(0, 1, in);
    context_->PSSetConstantBuffers(1, 1, fsr_buffer_.GetAddressOf());
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* none1[1] = {nullptr};
    context_->PSSetShaderResources(0, 1, none1);
    return true;
}

bool D3d11Renderer::render_anime4k(ID3D11Texture2D* texture, uint32_t array_slice) {
    if (!anime4k_) return false;
    if (!shader_path_) {
        try { shader_path_ = std::make_unique<Nv12ShaderPipeline>(Nv12ShaderPipeline::create(device_.Get())); }
        catch (...) { anime4k_.reset(); return false; }
    }
    uint64_t key = ((uint64_t)(uintptr_t)texture << 32) | array_slice;
    PlaneViews views;
    auto it = shader_views_.find(key);
    if (it != shader_views_.end()) views = it->second;
    else {
        try { views = shader_path_->prepare_planes(device_.Get(), context_.Get(), texture, array_slice); }
        catch (const std::exception& e) {
            std::fprintf(stderr, "anime4k disabled for this source: %s\n", e.what());
            anime4k_.reset(); return false;
        }
        if (shader_views_.size() >= 24) shader_views_.clear();
        shader_views_[key] = views;
    }
    float crop[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    if (has_source_rect_ && source_rect_.right > source_rect_.left && source_rect_.bottom > source_rect_.top) {
        float tw = (float)std::max(1u, views.width), th = (float)std::max(1u, views.height);
        crop[0] = (float)(source_rect_.right - source_rect_.left) / tw;
        crop[1] = (float)(source_rect_.bottom - source_rect_.top) / th;
        crop[2] = (float)source_rect_.left / tw;
        crop[3] = (float)source_rect_.top / th;
    }
    RECT rect = aspect_dest_rect();
    uint32_t rw = (uint32_t)std::max(1L, rect.right - rect.left);
    uint32_t rh = (uint32_t)std::max(1L, rect.bottom - rect.top);
    if (sr_scale_ > 0.0f) {
        // Fixed scale: chain renders at crop*scale into the shared SR target,
        // then a blit fits it into the viewport rect.
        uint32_t cw = has_source_rect_
            ? (uint32_t)std::max(1L, source_rect_.right - source_rect_.left)
            : std::max(1u, views.width);
        uint32_t ch = has_source_rect_
            ? (uint32_t)std::max(1L, source_rect_.bottom - source_rect_.top)
            : std::max(1u, views.height);
        auto want = sr_target_size(cw, ch);
        ensure_fsr_target(device_.Get(), want.first, want.second);
        bool ok = anime4k_->render(device_.Get(), context_.Get(), views, views.width, views.height,
                                   crop, fsr_target_->rtv.Get(), 0, 0, want.first, want.second);
        if (!ok) return false;
        blit_target_to_viewport(fsr_target_->srv.Get());
        return true;
    }
    const float clear[4] = {0,0,0,0};
    context_->ClearRenderTargetView(render_target_.Get(), clear);
    return anime4k_->render(device_.Get(), context_.Get(), views, views.width, views.height,
                            crop, render_target_.Get(), rect.left, rect.top, rw, rh);
}

void D3d11Renderer::render_video_processor(ID3D11Texture2D* texture, uint32_t array_slice) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.FourCC = 0;
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    ivd.Texture2D.ArraySlice = array_slice;
    uint64_t key = ((uint64_t)(uintptr_t)texture << 32) | array_slice;
    ComPtr<ID3D11VideoProcessorInputView> view;
    auto it = input_views_.find(key);
    if (it != input_views_.end()) {
        view = it->second;
    } else {
        if (FAILED(video_device_->CreateVideoProcessorInputView(
                texture, enumerator_.Get(), &ivd, &view))) {
            D3D11_TEXTURE2D_DESC bad{};
            texture->GetDesc(&bad);
            native_log("CreateVideoProcessorInputView failed (slice=%u fmt=%d %ux%u)",
                       array_slice, (int)bad.Format, bad.Width, bad.Height);
            throw RenderError("CreateVideoProcessorInputView failed");
        }
        if (input_views_.size() >= 24) input_views_.clear();
        input_views_[key] = view;
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.OutputIndex = 0;
    stream.InputFrameOrField = 0;
    stream.pInputSurface = view.Get();
    const float clear[4] = {0,0,0,0};
    if (render_target_) context_->ClearRenderTargetView(render_target_.Get(), clear);
    HRESULT hr = video_context_->VideoProcessorBlt(processor_.Get(), output_view_.Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        native_log("VideoProcessorBlt failed hr=0x%08X ext=%d", (unsigned)hr, (int)vendor_extension_);
        throw RenderError("VideoProcessorBlt failed");
    }
}

bool D3d11Renderer::present(uint32_t sync) {
    UINT flags = sync == 0 ? DXGI_PRESENT_DO_NOT_WAIT : 0;
    HRESULT hr = swap_chain_->Present(sync, flags);
    // DO_NOT_WAIT returns WAS_STILL_DRAWING while the GPU is busy: the frame is
    // simply skipped this tick. Throwing here aborted the whole render tick and
    // froze playback (seen after quality switches / heavy VSR chains).
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
    if (FAILED(hr)) {
        native_log("Present failed hr=0x%08X", (unsigned)hr);
    }
    // A composition swap chain may be occluded until WinUI attaches it.
    // Count successful submissions, including DXGI_STATUS_OCCLUDED.
    return SUCCEEDED(hr);
}

bool D3d11Renderer::render_with_present(ID3D11Texture2D* texture, uint32_t slice, int sync) {
    std::lock_guard<std::mutex> lk(*gate_);
    if (anime4k_ && render_anime4k(texture, slice)) {
        return sync < 0 || present((uint32_t)sync);
    }
    if (fsr_ && render_sr(texture, slice)) {
        return sync < 0 || present((uint32_t)sync);
    }
    if (vendor_extension_ && sr_scale_ > 0.0f && vendor_vsr_kind() != 0) {
        try {
            render_vsr(texture, slice);
            return sync < 0 || present((uint32_t)sync);
        } catch (const std::exception& e) {
            native_log("render_vsr failed: %s", e.what());
            // fall through to the plain video-processor path
        }
    }
    if (render_shader(texture, slice)) {
        return sync < 0 || present((uint32_t)sync);
    }
    render_video_processor(texture, slice);
    return sync < 0 || present((uint32_t)sync);
}
bool D3d11Renderer::render(ID3D11Texture2D* t, uint32_t s) { return render_with_present(t, s, 1); }
bool D3d11Renderer::render_no_wait(ID3D11Texture2D* t, uint32_t s) { return render_with_present(t, s, 0); }
void D3d11Renderer::render_offscreen(ID3D11Texture2D* t, uint32_t s) { render_with_present(t, s, -1); }

} // namespace wdy
