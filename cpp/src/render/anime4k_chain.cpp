#define NOMINMAX
// Anime4K chain implementation. Keep comments ASCII.
#include "render/anime4k_chain.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>
#include <sstream>

namespace wdy {
namespace {

const char* TO_RGB_SOURCE = R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState      samp  : register(s0);

cbuffer Crop : register(b0) { float2 uv_scale; float2 uv_offset; };

float4 PSMain(VSOut i) : SV_Target
{
    float2 uv = i.uv * uv_scale + uv_offset;
    float y = texY.SampleLevel(samp, uv, 0).r * 255.0;
    float2 c = texUV.SampleLevel(samp, uv, 0).rg * 255.0;
    float yy = (y - 16.0) / 219.0;
    float2 cc = (c - 128.0) / 224.0;
    float r = yy + 1.5748 * cc.y;
    float g = yy - 0.1873 * cc.x - 0.4681 * cc.y;
    float b = yy + 1.8556 * cc.x;
    return float4(saturate(r), saturate(g), saturate(b), 1.0);
}
)HLSL";

const char* VERTEX_SOURCE = R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}
)HLSL";

const char* FINAL_SOURCE = R"HLSL(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

Texture2D<float4> texMain : register(t0);
SamplerState      samp    : register(s0);

float4 PSMain(VSOut i) : SV_Target
{
    return float4(texMain.SampleLevel(samp, i.uv, 0).rgb, 1.0);
}
)HLSL";

ComPtr<ID3DBlob> compile(const char* source, const char* entry, const char* target, const char* name) {
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr,
                            entry, target, 0, 0, &code, &errors);
    if (FAILED(hr) || !code) {
        std::string msg = errors ? std::string((char*)errors->GetBufferPointer(), errors->GetBufferSize()) : "";
        throw Anime4kError(std::string("D3DCompile(") + name + "): " + msg);
    }
    return code;
}

// Evaluates mpv postfix size expressions like "conv2d_tf.w 2 *".
uint32_t eval_size(const char* expr, const std::unordered_map<std::string, std::pair<uint32_t,uint32_t>>& sizes,
                   uint32_t fallback) {
    if (!expr || !*expr) return fallback;
    std::vector<float> stack;
    std::istringstream ss(expr);
    std::string tok;
    while (ss >> tok) {
        if (tok == "*" || tok == "/" || tok == "+" || tok == "-") {
            if (stack.size() < 2) return fallback;
            float r = stack.back(); stack.pop_back();
            float l = stack.back(); stack.pop_back();
            float v = tok == "*" ? l * r : tok == "/" ? l / std::max(r, 1e-6f)
                    : tok == "+" ? l + r : l - r;
            stack.push_back(v);
        } else {
            size_t dot = tok.find('.');
            if (dot != std::string::npos) {
                std::string name = tok.substr(0, dot), dim = tok.substr(dot + 1);
                auto it = sizes.find(name);
                if (it == sizes.end()) return fallback;
                stack.push_back(dim == "w" ? (float)it->second.first : (float)it->second.second);
            } else {
                try { stack.push_back(std::stof(tok)); } catch (...) { return fallback; }
            }
        }
    }
    if (stack.empty()) return fallback;
    return (uint32_t)std::max(1.0f, stack.back());
}

bool binds_contains(const PassDef& def, const char* name) {
    for (size_t i = 0; i < def.bind_count; ++i)
        if (def.binds[i] && std::strcmp(def.binds[i], name) == 0) return true;
    return false;
}

} // namespace

void Anime4kChain::ensure(ID3D11Device* device, const std::string& key, uint32_t w, uint32_t h, uint32_t comp) {
    auto it = slots_.find(key);
    if (it != slots_.end() && it->second.width == w && it->second.height == h && it->second.components == comp)
        return;
    Slot slot;
    slot.width = std::max(1u, w); slot.height = std::max(1u, h); slot.components = comp;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = slot.width; td.Height = slot.height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &slot.texture)))
        throw Anime4kError("CreateTexture2D(anime4k) failed");
    if (FAILED(device->CreateRenderTargetView(slot.texture.Get(), nullptr, &slot.rtv)))
        throw Anime4kError("CreateRenderTargetView(a4k) failed");
    if (FAILED(device->CreateShaderResourceView(slot.texture.Get(), nullptr, &slot.srv)))
        throw Anime4kError("CreateShaderResourceView(a4k) failed");
    slots_[key] = std::move(slot);
}

Anime4kChain Anime4kChain::create(ID3D11Device* device, const PassDef* table, size_t count) {
    Anime4kChain chain;
    auto vs = compile(VERTEX_SOURCE, "VSMain", "vs_5_0", "vs");
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &chain.vertex_)))
        throw Anime4kError("CreateVertexShader(a4k) failed");
    auto rgb = compile(TO_RGB_SOURCE, "PSMain", "ps_5_0", "to-rgb");
    if (FAILED(device->CreatePixelShader(rgb->GetBufferPointer(), rgb->GetBufferSize(), nullptr, &chain.to_rgb_)))
        throw Anime4kError("CreatePixelShader(to-rgb) failed");
    auto fin = compile(FINAL_SOURCE, "PSMain", "ps_5_0", "final");
    if (FAILED(device->CreatePixelShader(fin->GetBufferPointer(), fin->GetBufferSize(), nullptr, &chain.final_pass_)))
        throw Anime4kError("CreatePixelShader(final) failed");

    chain.passes_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        CompiledPass pass;
        pass.def = &table[i];
        auto blob = compile(pass.def->hlsl, "PSMain", "ps_5_0", pass.def->name);
        if (FAILED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &pass.pixel)))
            throw Anime4kError(std::string("CreatePixelShader(a4k ") + pass.def->name + ") failed");
        chain.passes_.push_back(std::move(pass));
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f; sd.MaxLOD = FLT_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &chain.sampler_)))
        throw Anime4kError("CreateSamplerState(a4k) failed");

    // 8 base floats + 4 per named texture.
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = (UINT)((8 + 4 * A4K_MAX_NAMED) * 4);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&bd, nullptr, &chain.cbuffer_)))
        throw Anime4kError("CreateBuffer(a4k) failed");
    return chain;
}

bool Anime4kChain::render(ID3D11Device* device, ID3D11DeviceContext* context,
                          const PlaneViews& planes, uint32_t source_w, uint32_t source_h,
                          const float crop[4], ID3D11RenderTargetView* output_rtv,
                          int out_x, int out_y, uint32_t out_w, uint32_t out_h) {
    source_w = std::max(1u, source_w); source_h = std::max(1u, source_h);
    ensure(device, "main_a", source_w, source_h, 4);
    ensure(device, "main_b", source_w, source_h, 4);

    // NV12 -> RGBA8 into main_a.
    {
        Slot& main = slots_["main_a"];
        float crop_values[4] = {crop[0], crop[1], crop[2], crop[3]};
        context->OMSetRenderTargets(1, main.rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp{}; vp.Width = (float)main.width; vp.Height = (float)main.height; vp.MaxDepth = 1;
        context->RSSetViewports(1, &vp);
        context->VSSetShader(vertex_.Get(), nullptr, 0);
        context->PSSetShader(to_rgb_.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = {planes.luma.Get(), planes.chroma.Get()};
        context->PSSetShaderResources(0, 2, srvs);
        ID3D11SamplerState* samp = sampler_.Get();
        context->PSSetSamplers(0, 1, &samp);
        context->UpdateSubresource(cbuffer_.Get(), 0, nullptr, crop_values, 0, 0);
        ID3D11Buffer* cb = cbuffer_.Get();
        context->PSSetConstantBuffers(0, 1, &cb);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
        context->PSSetShaderResources(0, 2, none);
    }

    std::string current = "main_a", alternate = "main_b";
    size_t stop_after = (size_t)-1;
    if (const char* s = std::getenv("WDY_A4K_STOP")) { try { stop_after = (size_t)std::stoul(s); } catch (...) {} }
    bool skip_clamp = std::getenv("WDY_A4K_SKIP_CLAMP") != nullptr;

    for (size_t index = 0; index < passes_.size(); ++index) {
        if (skip_clamp && index < 3) continue;
        if (index >= stop_after) break;
        const PassDef& def = *passes_[index].def;
        auto cur_it = slots_.find(current);
        if (cur_it == slots_.end()) return false;
        std::pair<uint32_t,uint32_t> current_size{cur_it->second.width, cur_it->second.height};

        std::unordered_map<std::string, std::pair<uint32_t,uint32_t>> sizes;
        sizes["MAIN"] = current_size;
        sizes["HOOKED"] = current_size;
        for (auto& [name, slot] : slots_) sizes[name] = {slot.width, slot.height};

        uint32_t width = eval_size(def.width, sizes, current_size.first);
        uint32_t height = eval_size(def.height, sizes, current_size.second);

        const char* save_named = (def.save && std::strcmp(def.save, "MAIN") != 0) ? def.save : nullptr;
        bool pingpong = false;
        std::string output_key;
        if (save_named) {
            if (binds_contains(def, save_named)) { pingpong = true; output_key = std::string(save_named) + "__tmp"; }
            else output_key = save_named;
        } else output_key = alternate;
        uint32_t components = std::max(1u, def.components);
        ensure(device, output_key, width, height, components);
        if (save_named) sizes[output_key] = {width, height};

        // Named binds in declaration order, deduped, capped.
        std::vector<const char*> named;
        for (size_t i = 0; i < def.bind_count; ++i) {
            const char* b = def.binds[i];
            if (!b || std::strcmp(b, "HOOKED") == 0 || std::strcmp(b, "MAIN") == 0) continue;
            bool dup = false; for (auto* n : named) if (std::strcmp(n, b) == 0) dup = true;
            if (!dup) named.push_back(b);
        }
        if (named.size() > A4K_MAX_NAMED) named.resize(A4K_MAX_NAMED);

        std::vector<float> constants(8 + 4 * A4K_MAX_NAMED, 0.0f);
        constants[0] = (float)current_size.first;  constants[1] = (float)current_size.second;
        constants[2] = 1.0f / (float)std::max(1u, current_size.first);
        constants[3] = 1.0f / (float)std::max(1u, current_size.second);
        constants[4] = (float)current_size.first;  constants[5] = (float)current_size.second;
        constants[6] = constants[2]; constants[7] = constants[3];
        for (size_t i = 0; i < named.size(); ++i) {
            auto it = sizes.find(named[i]);
            auto wh = it != sizes.end() ? it->second : std::pair<uint32_t,uint32_t>{width, height};
            constants[8 + 4*i]  = (float)wh.first;
            constants[9 + 4*i]  = (float)wh.second;
            constants[10 + 4*i] = 1.0f / (float)std::max(1u, wh.first);
            constants[11 + 4*i] = 1.0f / (float)std::max(1u, wh.second);
        }

        std::vector<ID3D11ShaderResourceView*> srvs;
        srvs.push_back(cur_it->second.srv.Get());
        for (auto* name : named) {
            auto it = slots_.find(name);
            srvs.push_back(it != slots_.end() ? it->second.srv.Get() : nullptr);
        }

        Slot& out_slot = slots_[output_key];
        context->OMSetRenderTargets(1, out_slot.rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp{}; vp.Width = (float)out_slot.width; vp.Height = (float)out_slot.height; vp.MaxDepth = 1;
        context->RSSetViewports(1, &vp);
        context->VSSetShader(vertex_.Get(), nullptr, 0);
        context->PSSetShader(passes_[index].pixel.Get(), nullptr, 0);
        context->PSSetShaderResources(0, (UINT)srvs.size(), srvs.data());
        ID3D11SamplerState* samp = sampler_.Get();
        context->PSSetSamplers(0, 1, &samp);
        context->UpdateSubresource(cbuffer_.Get(), 0, nullptr, constants.data(), 0, 0);
        ID3D11Buffer* cb = cbuffer_.Get();
        context->PSSetConstantBuffers(0, 1, &cb);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->Draw(3, 0);
        std::vector<ID3D11ShaderResourceView*> none(srvs.size(), nullptr);
        context->PSSetShaderResources(0, (UINT)none.size(), none.data());

        if (save_named) {
            if (pingpong) {
                auto tmp = slots_.find(output_key);
                if (tmp != slots_.end()) {
                    slots_[save_named] = std::move(tmp->second);
                    slots_.erase(tmp);
                }
            }
        } else {
            std::swap(current, alternate);
        }
    }

    std::string final_key = current;
    if (const char* show = std::getenv("WDY_A4K_SHOW")) {
        if (slots_.count(show)) final_key = show;
    }
    auto fin_it = slots_.find(final_key);
    if (fin_it == slots_.end()) return false;
    context->OMSetRenderTargets(1, &output_rtv, nullptr);
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = (float)out_x; vp.TopLeftY = (float)out_y;
    vp.Width = (float)std::max(1u, out_w); vp.Height = (float)std::max(1u, out_h); vp.MaxDepth = 1;
    context->RSSetViewports(1, &vp);
    context->VSSetShader(vertex_.Get(), nullptr, 0);
    context->PSSetShader(final_pass_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* main_srv = fin_it->second.srv.Get();
    context->PSSetShaderResources(0, 1, &main_srv);
    ID3D11SamplerState* samp = sampler_.Get();
    context->PSSetSamplers(0, 1, &samp);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* none1[1] = {nullptr};
    context->PSSetShaderResources(0, 1, none1);
    return true;
}

} // namespace wdy
