// NV12 shader pipeline implementation. Keep comments ASCII.
#include "render/shader_pipeline.h"

#include <d3dcompiler.h>
#include <cstring>

namespace wdy {
namespace {

// Identical to rust render/shader.rs SHADER_SOURCE. BT.709 limited->full.
const char* SHADER_SOURCE = R"HLSL(
struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState      samp  : register(s0);

cbuffer Crop : register(b0)
{
    float2 uv_scale;
    float2 uv_offset;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOut i) : SV_Target
{
    float2 uv = i.uv * uv_scale + uv_offset;
    float y  = texY.Sample(samp, uv).r * 255.0;
    float2 c = texUV.Sample(samp, uv).rg * 255.0;
    float yy = (y - 16.0) / 219.0;
    float2 cc = (c - 128.0) / 224.0;
    float r = yy + 1.5748 * cc.y;
    float g = yy - 0.1873 * cc.x - 0.4681 * cc.y;
    float b = yy + 1.8556 * cc.x;
    return float4(saturate(r), saturate(g), saturate(b), 1.0);
}
)HLSL";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompile(SHADER_SOURCE, std::strlen(SHADER_SOURCE), nullptr, nullptr, nullptr,
                            entry, target, 0, 0, &code, &errors);
    if (FAILED(hr) || !code) {
        std::string msg = errors ? std::string((char*)errors->GetBufferPointer(), errors->GetBufferSize()) : "";
        throw ShaderError(std::string("D3DCompile(") + entry + "): " + msg);
    }
    return code;
}

// Creates one plane SRV. array_slice>=0 -> Texture2DArray view; else Texture2D.
ComPtr<ID3D11ShaderResourceView> plane_view(ID3D11Device* device, ID3D11Resource* resource,
                                            DXGI_FORMAT format, int array_slice) {
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = format;
    if (array_slice >= 0) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = 0;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.FirstArraySlice = (UINT)array_slice;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = 0;
        desc.Texture2D.MipLevels = 1;
    }
    ComPtr<ID3D11ShaderResourceView> view;
    HRESULT hr = device->CreateShaderResourceView(resource, &desc, &view);
    if (FAILED(hr) || !view) throw ShaderError("CreateShaderResourceView failed");
    return view;
}

} // namespace

Nv12ShaderPipeline Nv12ShaderPipeline::create(ID3D11Device* device) {
    Nv12ShaderPipeline p;
    auto vs = compile("VSMain", "vs_5_0");
    auto ps = compile("PSMain", "ps_5_0");
    HRESULT hr = device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &p.vertex_);
    if (FAILED(hr)) throw ShaderError("CreateVertexShader failed");
    hr = device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &p.pixel_);
    if (FAILED(hr)) throw ShaderError("CreatePixelShader failed");

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sd, &p.sampler_);
    if (FAILED(hr)) throw ShaderError("CreateSamplerState failed");

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 16; // float2 scale + float2 offset
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = device->CreateBuffer(&cb, nullptr, &p.crop_buffer_);
    if (FAILED(hr)) throw ShaderError("CreateBuffer(crop) failed");
    return p;
}

PlaneViews Nv12ShaderPipeline::prepare_planes(ID3D11Device* device, ID3D11DeviceContext* context,
                                              ID3D11Texture2D* source, uint32_t array_slice) const {
    D3D11_TEXTURE2D_DESC sd{};
    source->GetDesc(&sd);
    if (sd.Format != DXGI_FORMAT_NV12) throw ShaderError("shader path needs NV12 input");

    ComPtr<ID3D11Resource> src_res;
    source->QueryInterface(IID_PPV_ARGS(&src_res));

    // Fast path: decoder pool is shader-readable -> build views directly on
    // the decoded texture array slice (zero copy).
    D3D11_SHADER_RESOURCE_VIEW_DESC probe{};
    probe.Format = DXGI_FORMAT_R8_UNORM;
    probe.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    probe.Texture2DArray.MipLevels = 1;
    probe.Texture2DArray.ArraySize = 1;
    probe.Texture2DArray.FirstArraySlice = array_slice;
    ComPtr<ID3D11ShaderResourceView> test;
    bool direct = SUCCEEDED(device->CreateShaderResourceView(src_res.Get(), &probe, &test));

    PlaneViews out;
    if (direct) {
        int slice = sd.ArraySize > 1 ? (int)array_slice : -1;
        out.luma = plane_view(device, src_res.Get(), DXGI_FORMAT_R8_UNORM, slice);
        out.chroma = plane_view(device, src_res.Get(), DXGI_FORMAT_R8G8_UNORM, slice);
        out.width = sd.Width; out.height = sd.Height;
        return out;
    }

    // Copy fallback into a shader-bindable NV12 shadow texture.
    D3D11_TEXTURE2D_DESC tdesc{};
    tdesc.Width = sd.Width; tdesc.Height = sd.Height;
    tdesc.MipLevels = 1; tdesc.ArraySize = 1;
    tdesc.Format = DXGI_FORMAT_NV12;
    tdesc.SampleDesc.Count = 1;
    tdesc.Usage = D3D11_USAGE_DEFAULT;
    tdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = device->CreateTexture2D(&tdesc, nullptr, &out.shadow);
    if (FAILED(hr)) throw ShaderError("CreateTexture2D(shadow) failed");
    ComPtr<ID3D11Resource> shadow_res;
    out.shadow->QueryInterface(IID_PPV_ARGS(&shadow_res));
    UINT src_sub = array_slice * (sd.MipLevels ? sd.MipLevels : 1);
    context->CopySubresourceRegion(shadow_res.Get(), 0, 0, 0, 0, src_res.Get(), src_sub, nullptr);
    out.luma = plane_view(device, shadow_res.Get(), DXGI_FORMAT_R8_UNORM, -1);
    out.chroma = plane_view(device, shadow_res.Get(), DXGI_FORMAT_R8G8_UNORM, -1);
    out.width = sd.Width; out.height = sd.Height;
    return out;
}

void Nv12ShaderPipeline::render(ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                                const PlaneViews& views, const D3D11_VIEWPORT& viewport,
                                int crop_x, int crop_y, int crop_w, int crop_h) const {
    // Crop (coded pixels) -> UV scale/offset.
    float tex_w = (float)(views.width ? views.width : 1);
    float tex_h = (float)(views.height ? views.height : 1);
    float sx = 1.0f, sy = 1.0f, ox = 0.0f, oy = 0.0f;
    if (crop_w > 0 && crop_h > 0) {
        sx = (float)crop_w / tex_w; sy = (float)crop_h / tex_h;
        ox = (float)crop_x / tex_w; oy = (float)crop_y / tex_h;
    }
    float constants[4] = { sx, sy, ox, oy };
    context->UpdateSubresource(crop_buffer_.Get(), 0, nullptr, constants, 0, 0);

    // Clear outside video transparent (matches VP path letterbox).
    const float clear[4] = {0,0,0,0};
    context->ClearRenderTargetView(rtv, clear);
    context->OMSetRenderTargets(1, &rtv, nullptr);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex_.Get(), nullptr, 0);
    context->PSSetShader(pixel_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { views.luma.Get(), views.chroma.Get() };
    context->PSSetShaderResources(0, 2, srvs);
    context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context->VSSetConstantBuffers(0, 1, crop_buffer_.GetAddressOf());
    context->PSSetConstantBuffers(0, 1, crop_buffer_.GetAddressOf());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->Draw(3, 0);
    // A plane view pins the entire decoder array on the shared context, even after Stop.
    ID3D11ShaderResourceView* none[2] = {};
    context->PSSetShaderResources(0, 2, none);
}

} // namespace wdy
