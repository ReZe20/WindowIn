// FidelityFX Super Resolution 1.0 (EASU + RCAS) for the NV12 shader path.
// C++ port of rust render/fsr.rs. Two passes; HLSL is verbatim from Rust.
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <stdexcept>

namespace wdy {

class FsrError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Microsoft::WRL::ComPtr;

// Compiled EASU/RCAS shader pair plus the shared sampler.
class FsrPipeline {
public:
    static FsrPipeline create(ID3D11Device* device);
    ID3D11VertexShader* vertex() const { return vertex_.Get(); }
    ID3D11PixelShader* easu() const { return easu_.Get(); }
    ID3D11PixelShader* rcas() const { return rcas_.Get(); }
    ID3D11SamplerState* sampler() const { return sampler_.Get(); }

private:
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> easu_;
    ComPtr<ID3D11PixelShader> rcas_;
    ComPtr<ID3D11SamplerState> sampler_;
};

} // namespace wdy
