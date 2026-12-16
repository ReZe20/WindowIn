#include "render/blit_pipeline.h"

#include <d3dcompiler.h>

#include <cstring>
#include <string>

namespace wdy {
namespace {

const char* kBlitHlsl = R"(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSMain(uint id : SV_VertexID) {
    float2 uv = float2((id << 1) & 2, id & 2);
    VSOut o;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

Texture2D tex : register(t0);
SamplerState samp : register(s0);

float4 PSMain(VSOut i) : SV_Target {
    return tex.Sample(samp, i.uv);
}
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompile(kBlitHlsl, std::strlen(kBlitHlsl), nullptr, nullptr, nullptr,
                            entry, target, 0, 0, &code, &errors);
    if (FAILED(hr) || !code) {
        std::string msg = errors
            ? std::string((char*)errors->GetBufferPointer(), errors->GetBufferSize())
            : std::string();
        throw BlitError(std::string("D3DCompile(") + entry + "): " + msg);
    }
    return code;
}

} // namespace

BlitPipeline BlitPipeline::create(ID3D11Device* device) {
    BlitPipeline p;
    auto vs = compile("VSMain", "vs_5_0");
    auto ps = compile("PSMain", "ps_5_0");
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &p.vertex_)))
        throw BlitError("CreateVertexShader(blit) failed");
    if (FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &p.pixel_)))
        throw BlitError("CreatePixelShader(blit) failed");

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &p.sampler_)))
        throw BlitError("CreateSamplerState(blit) failed");
    return p;
}

void BlitPipeline::render(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                          ID3D11ShaderResourceView* srv, const D3D11_VIEWPORT& vp) const {
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->RSSetViewports(1, &vp);
    context->VSSetShader(vertex_.Get(), nullptr, 0);
    context->PSSetShader(pixel_.Get(), nullptr, 0);
    context->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState* samp = sampler_.Get();
    context->PSSetSamplers(0, 1, &samp);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
}

} // namespace wdy
