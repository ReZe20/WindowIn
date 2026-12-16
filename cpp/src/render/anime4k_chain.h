// Anime4K v4.0 runtime (C++ port of rust render/anime4k.rs).
// Runs the generated GLSL->HLSL pass tables on D3D11.
#pragma once

#include "render/anime4k_shaders.h"
#include "render/shader_pipeline.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace wdy {

class Anime4kError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

constexpr size_t A4K_MAX_NAMED = 12;

// Runs one Anime4K chain (efficiency or quality).
class Anime4kChain {
public:
    static Anime4kChain create(ID3D11Device* device, const PassDef* table, size_t count);

    // Runs the chain and draws the result into output_rtv inside output_rect.
    // crop = [uv_scale.x, uv_scale.y, uv_offset.x, uv_offset.y].
    bool render(ID3D11Device* device, ID3D11DeviceContext* context,
                const PlaneViews& planes, uint32_t source_w, uint32_t source_h,
                const float crop[4], ID3D11RenderTargetView* output_rtv,
                int out_x, int out_y, uint32_t out_w, uint32_t out_h);

private:
    Anime4kChain() = default;
    struct Slot {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv;
        uint32_t width = 0, height = 0, components = 0;
    };
    struct CompiledPass { const PassDef* def = nullptr; ComPtr<ID3D11PixelShader> pixel; };
    void ensure(ID3D11Device* device, const std::string& key, uint32_t w, uint32_t h, uint32_t comp);

    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> to_rgb_;
    ComPtr<ID3D11PixelShader> final_pass_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> cbuffer_;
    std::vector<CompiledPass> passes_;
    std::unordered_map<std::string, Slot> slots_;
};

} // namespace wdy
