// Simple BGRA SRV -> swap-chain rect blit (fullscreen triangle + linear sample).
// Used when a super-resolution pass renders into an intermediate target whose
// size is fixed (crop * scale) and the result must be fitted to the viewport.
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <stdexcept>

namespace wdy {

class BlitError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

class BlitPipeline {
public:
    static BlitPipeline create(ID3D11Device* device);

    // Samples `srv` into `rtv` within `viewport`; caller clears the target.
    void render(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                ID3D11ShaderResourceView* srv, const D3D11_VIEWPORT& viewport) const;

private:
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> pixel_;
    ComPtr<ID3D11SamplerState> sampler_;
};

} // namespace wdy
