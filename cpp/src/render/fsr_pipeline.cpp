// FSR 1.0 pipeline implementation. HLSL is verbatim from rust render/fsr.rs.
#include "render/fsr_pipeline.h"

#include <d3dcompiler.h>
#include <cstring>
#include <cfloat>
#include <string>

namespace wdy {
namespace {

const char* FSR_CONSTANTS = R"HLSL(
cbuffer Fsr : register(b1)
{
    float2 tex_size;   // full NV12 texture size (texels)
    float2 dst_size;   // RCAS input size (texels)
}
)HLSL";

const char* EASU_SOURCE = R"HLSL(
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
}
)HLSL";

const char* EASU_BODY = R"HLSL(
float3 easu_tex(float2 texel)
{
    float2 tuv = (texel + 0.5) / tex_size;
    float y = texY.SampleLevel(samp, tuv, 0).r * 255.0;
    float2 c = texUV.SampleLevel(samp, tuv, 0).rg * 255.0;
    float yy = (y - 16.0) / 219.0;
    float2 cc = (c - 128.0) / 224.0;
    return float3(
        yy + 1.5748 * cc.y,
        yy - 0.1873 * cc.x - 0.4681 * cc.y,
        yy + 1.8556 * cc.x);
}

float easu_luma2(float3 c)
{
    return c.b * 0.5 + (c.r * 0.5 + c.g);
}

void easu_set(inout float2 dir, inout float len, float w,
              float lA, float lB, float lC, float lD, float lE)
{
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = 1.0 / max(lenX, 1e-8);
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;

    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = 1.0 / max(lenY, 1e-8);
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easu_tap(inout float3 aC, inout float aW, float2 offset, float2 dir, float2 len2,
              float lob, float clp, float3 c)
{
    float2 v;
    v.x = offset.x * dir.x + offset.y * dir.y;
    v.y = offset.x * (-dir.y) + offset.y * dir.x;
    v *= len2;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = (2.0 / 5.0) * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = (25.0 / 16.0) * wB - (25.0 / 16.0 - 1.0);
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

float4 PSEasu(VSOut i) : SV_Target
{
    float2 suv = i.uv * uv_scale + uv_offset;
    float2 pp = suv * tex_size - 0.5;
    float2 fp = floor(pp);
    pp -= fp;

    float3 b = easu_tex(fp + float2(0.0, -1.0));
    float3 c = easu_tex(fp + float2(1.0, -1.0));
    float3 e = easu_tex(fp + float2(-1.0, 0.0));
    float3 f = easu_tex(fp + float2(0.0, 0.0));
    float3 g = easu_tex(fp + float2(1.0, 0.0));
    float3 h = easu_tex(fp + float2(2.0, 0.0));
    float3 i4 = easu_tex(fp + float2(-1.0, 1.0));
    float3 j = easu_tex(fp + float2(0.0, 1.0));
    float3 k = easu_tex(fp + float2(1.0, 1.0));
    float3 l = easu_tex(fp + float2(2.0, 1.0));
    float3 n = easu_tex(fp + float2(0.0, 2.0));
    float3 o = easu_tex(fp + float2(1.0, 2.0));

    float bL = easu_luma2(b), cL = easu_luma2(c);
    float eL = easu_luma2(e), fL = easu_luma2(f), gL = easu_luma2(g), hL = easu_luma2(h);
    float iL = easu_luma2(i4), jL = easu_luma2(j), kL = easu_luma2(k), lL = easu_luma2(l);
    float nL = easu_luma2(n), oL = easu_luma2(o);

    float2 dir = float2(0.0, 0.0);
    float len = 0.0;
    easu_set(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    easu_set(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    easu_set(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    easu_set(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);

    float2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    bool zro = dirR < (1.0 / 32768.0);
    dirR = zro ? 1.0 : rsqrt(dirR);
    dir.x = zro ? 1.0 : dir.x;
    dir *= dirR;

    len = len * 0.5;
    len *= len;

    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    float3 min4 = min(min(min(j, k), g), f);
    float3 max4 = max(max(max(j, k), g), f);

    float3 aC = float3(0.0, 0.0, 0.0);
    float aW = 0.0;
    easu_tap(aC, aW, float2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easu_tap(aC, aW, float2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easu_tap(aC, aW, float2(-1.0, 1.0) - pp, dir, len2, lob, clp, i4);
    easu_tap(aC, aW, float2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    easu_tap(aC, aW, float2(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    easu_tap(aC, aW, float2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    easu_tap(aC, aW, float2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    easu_tap(aC, aW, float2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    easu_tap(aC, aW, float2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    easu_tap(aC, aW, float2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    easu_tap(aC, aW, float2(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    easu_tap(aC, aW, float2(0.0, 2.0) - pp, dir, len2, lob, clp, n);

    float3 pix = clamp(aC / aW, min4, max4);
    return float4(saturate(pix), 1.0);
}
)HLSL";

const char* RCAS_SOURCE = R"HLSL(
struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

Texture2D<float4> texSR : register(t0);
SamplerState      samp  : register(s0);

cbuffer Fsr : register(b1)
{
    float2 tex_size;
    float2 dst_size;
};

#define RCAS_SHARPNESS_STOPS 0.0

float4 PSRcas(VSOut i) : SV_Target
{
    float2 tx = 1.0 / dst_size;
    float3 b = texSR.SampleLevel(samp, i.uv + float2(0.0, -1.0) * tx, 0).rgb;
    float3 d = texSR.SampleLevel(samp, i.uv + float2(-1.0, 0.0) * tx, 0).rgb;
    float4 ee = texSR.SampleLevel(samp, i.uv, 0);
    float3 e = ee.rgb;
    float3 f = texSR.SampleLevel(samp, i.uv + float2(1.0, 0.0) * tx, 0).rgb;
    float3 h = texSR.SampleLevel(samp, i.uv + float2(0.0, 1.0) * tx, 0).rgb;

    float bL = b.b * 0.5 + (b.r * 0.5 + b.g);
    float dL = d.b * 0.5 + (d.r * 0.5 + d.g);
    float eL = e.b * 0.5 + (e.r * 0.5 + e.g);
    float fL = f.b * 0.5 + (f.r * 0.5 + f.g);
    float hL = h.b * 0.5 + (h.r * 0.5 + h.g);

    float3 mn4 = min(min(min(b, d), f), h);
    float3 mx4 = max(max(max(b, d), f), h);
    float minL = min(min(min(bL, dL), fL), hL);

    float lowerLimMul = clamp(eL / max(minL, 1e-8), 0.0, 1.0);
    float3 hitMin = mn4 / max(4.0 * mx4, 1e-8) * lowerLimMul;
    float3 hitMax = (float3(1.0, 1.0, 1.0) - mx4) / (4.0 * mn4 - 4.0 - 1e-8);
    float3 lobeRGB = max(-hitMin, hitMax);
    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(max(lobeRGB.r, lobeRGB.g), lobeRGB.b), 0.0))
        * exp2(-float(RCAS_SHARPNESS_STOPS));

    float rcpL = 1.0 / (4.0 * lobe + 1.0);
    float3 pix = (lobe * (b + d + f + h) + e) * rcpL;
    return float4(saturate(pix), ee.a);
}
)HLSL";

const char* VERTEX_SOURCE = R"HLSL(
struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}
)HLSL";

ComPtr<ID3DBlob> compile(const char* source, const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr,
                            entry, target, 0, 0, &code, &errors);
    if (FAILED(hr) || !code) {
        std::string msg = errors ? std::string((char*)errors->GetBufferPointer(), errors->GetBufferSize()) : "";
        throw FsrError(std::string("D3DCompile(") + entry + "): " + msg);
    }
    return code;
}

} // namespace

FsrPipeline FsrPipeline::create(ID3D11Device* device) {
    auto vs = compile(VERTEX_SOURCE, "VSMain", "vs_5_0");
    std::string easu_src = std::string(EASU_SOURCE) + FSR_CONSTANTS + EASU_BODY;
    auto easu = compile(easu_src.c_str(), "PSEasu", "ps_5_0");
    auto rcas = compile(RCAS_SOURCE, "PSRcas", "ps_5_0");

    FsrPipeline p;
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &p.vertex_)))
        throw FsrError("CreateVertexShader(fsr) failed");
    if (FAILED(device->CreatePixelShader(easu->GetBufferPointer(), easu->GetBufferSize(), nullptr, &p.easu_)))
        throw FsrError("CreatePixelShader(EASU) failed");
    if (FAILED(device->CreatePixelShader(rcas->GetBufferPointer(), rcas->GetBufferSize(), nullptr, &p.rcas_)))
        throw FsrError("CreatePixelShader(RCAS) failed");

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f; sd.MaxLOD = FLT_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &p.sampler_)))
        throw FsrError("CreateSamplerState(fsr) failed");
    return p;
}

} // namespace wdy
