// L6c probe: Anime4K chain compile (all passes) + render one frame offscreen.
#include "render/anime4k_chain.h"
#include "decode/d3d11_context.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;
static int fails = 0;
#define EXPECT(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)

static ComPtr<ID3D11Texture2D> make_nv12(ID3D11Device* dev, uint32_t w, uint32_t h, uint8_t y) {
    std::vector<uint8_t> data((size_t)w*h*3/2, 128);
    std::fill(data.begin(), data.begin()+w*h, y);
    D3D11_TEXTURE2D_DESC td{};
    td.Width=w; td.Height=h; td.MipLevels=1; td.ArraySize=1; td.Format=DXGI_FORMAT_NV12;
    td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT; td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{}; init.pSysMem=data.data(); init.SysMemPitch=w;
    ComPtr<ID3D11Texture2D> tex;
    dev->CreateTexture2D(&td,&init,&tex);
    return tex;
}

int main() {
    try {
        auto ctx = wdy::D3d11Context::create();
        auto* dev = ctx->device(); auto* dc = ctx->context();
        auto sp = wdy::Nv12ShaderPipeline::create(dev);

        // Compile both tables: every generated HLSL pass must compile.
        auto eff = wdy::Anime4kChain::create(dev, wdy::EFFICIENCY, wdy::EFFICIENCY_COUNT);
        std::printf("EFFICIENCY chain: %zu passes compiled\n", wdy::EFFICIENCY_COUNT);
        auto qual = wdy::Anime4kChain::create(dev, wdy::QUALITY, wdy::QUALITY_COUNT);
        std::printf("QUALITY chain: %zu passes compiled\n", wdy::QUALITY_COUNT);
        EXPECT(wdy::EFFICIENCY_COUNT > 0 && wdy::QUALITY_COUNT > 0, "tables non-empty");

        // Render one white frame through the EFFICIENCY chain into 32x32.
        auto nv12 = make_nv12(dev, 16, 16, 235);
        EXPECT(nv12 != nullptr, "create NV12");
        auto views = sp.prepare_planes(dev, dc, nv12.Get(), 0);
        D3D11_TEXTURE2D_DESC rtd{};
        rtd.Width=32; rtd.Height=32; rtd.MipLevels=1; rtd.ArraySize=1;
        rtd.Format=DXGI_FORMAT_B8G8R8A8_UNORM; rtd.SampleDesc.Count=1;
        rtd.Usage=D3D11_USAGE_DEFAULT; rtd.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> out_tex;
        EXPECT(SUCCEEDED(dev->CreateTexture2D(&rtd,nullptr,&out_tex)), "create output");
        ComPtr<ID3D11RenderTargetView> out_rtv;
        EXPECT(SUCCEEDED(dev->CreateRenderTargetView(out_tex.Get(),nullptr,&out_rtv)), "create out rtv");
        const float clear[4]={0,0,0,0};
        dc->ClearRenderTargetView(out_rtv.Get(), clear);
        float crop[4] = {1,1,0,0};
        bool ok = eff.render(dev, dc, views, 16, 16, crop, out_rtv.Get(), 0, 0, 32, 32);
        EXPECT(ok, "A4K chain rendered");

        // Read back center pixel: must be non-black (white input).
        D3D11_TEXTURE2D_DESC sd=rtd; sd.Usage=D3D11_USAGE_STAGING; sd.BindFlags=0; sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stage;
        EXPECT(SUCCEEDED(dev->CreateTexture2D(&sd,nullptr,&stage)), "staging");
        dc->CopyResource(stage.Get(), out_tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        EXPECT(SUCCEEDED(dc->Map(stage.Get(),0,D3D11_MAP_READ,0,&map)), "map");
        const uint8_t* p=(const uint8_t*)map.pData + 16*map.RowPitch + 16*4;
        printf("A4K center BGRA(%d,%d,%d)\n", p[0],p[1],p[2]);
        EXPECT(p[0] > 60 || p[1] > 60 || p[2] > 60, "A4K output non-black");
        dc->Unmap(stage.Get(),0);
    } catch (const std::exception& e) {
        printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    printf("L6c ANIME4K PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}
