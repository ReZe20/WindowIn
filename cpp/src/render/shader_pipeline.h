// NV12 -> BGRA pixel-shader path (C++ port of rust render/shader.rs).
// Master's default presentation path: Y as R8, UV as R8G8, BT.709 limited->full.
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace wdy {

class ShaderError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

// Bindable plane views for one decoded NV12 frame.
struct PlaneViews {
    ComPtr<ID3D11Texture2D> shadow;          // set on copy fallback
    ComPtr<ID3D11ShaderResourceView> luma;   // R8
    ComPtr<ID3D11ShaderResourceView> chroma; // R8G8
    uint32_t width = 0, height = 0;
};

class Nv12ShaderPipeline {
public:
    // Compiles the VS/PS pair, creates the sampler and the crop cbuffer.
    static Nv12ShaderPipeline create(ID3D11Device* device);

    // Build luma/chroma SRVs on the decoded texture (zero-copy if the decoder
    // pool is BIND_DECODER|BIND_SHADER_RESOURCE), else copy into a shadow NV12.
    PlaneViews prepare_planes(ID3D11Device* device, ID3D11DeviceContext* context,
                              ID3D11Texture2D* source, uint32_t array_slice) const;

    // Draws one frame into `rtv` within `viewport`, applying crop in coded
    // pixels. Does NOT clear or present (caller decides).
    void render(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                const PlaneViews& views, const D3D11_VIEWPORT& viewport,
                int crop_x, int crop_y, int crop_w, int crop_h) const;

    ID3D11VertexShader* vertex() const { return vertex_.Get(); }
    ID3D11PixelShader* pixel() const { return pixel_.Get(); }
    ID3D11SamplerState* sampler() const { return sampler_.Get(); }

private:
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> pixel_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> crop_buffer_;
};

} // namespace wdy
