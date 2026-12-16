// L6b probe: FSR EASU + RCAS offscreen (compile + render + readback).
// EASU upscales an NV12 source into BGRA; RCAS sharpens that target.
#include "render/fsr_pipeline.h"
#include "render/shader_pipeline.h"
#include "decode/d3d11_context.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;
static int fails = 0;
#define EXPECT(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)

static ComPtr<ID3D11Texture2D> make_nv12(ID3D11Device* dev, uint32_t w, uint32_t h, uint8_t y, uint8_t u, uint8_t v) {
    std::vector<uint8_t> data((size_t)w * h * 3 / 2);
    std::fill(data.begin(), data.begin() + w * h, y);
    size_t off = (size_t)w * h;
    for (size_t i = 0; i < (size_t)w * h / 2; i += 2) { data[off+i]=u; data[off+i+1]=v; }
    D3D11_TEXTURE2D_DESC td{};
    td.Width=w; td.Height=h; td.MipLevels=1; td.ArraySize=1; td.Format=DXGI_FORMAT_NV12;
    td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT; td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{}; init.pSysMem=data.data(); init.SysMemPitch=w;
    ComPtr<ID3D11Texture2D> tex;
    dev->CreateTexture2D(&td,&init,&tex);
    return tex;
}

static ComPtr<ID3D11Texture2D> make_bgra_target(ID3D11Device* dev, uint32_t w, uint32_t h) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width=w; td.Height=h; td.MipLevels=1; td.ArraySize=1; td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count=1; td.Usage=D3D11_USAGE_DEFAULT;
    td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    dev->CreateTexture2D(&td,nullptr,&tex);
    return tex;
}

static bool read_center(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* src, uint8_t out[4]) {
    D3D11_TEXTURE2D_DESC td{}; src->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd=td; sd.Usage=D3D11_USAGE_STAGING; sd.BindFlags=0; sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage;
    if (FAILED(dev->CreateTexture2D(&sd,nullptr,&stage))) return false;
    ctx->CopyResource(stage.Get(), src);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(ctx->Map(stage.Get(),0,D3D11_MAP_READ,0,&map))) return false;
    const uint8_t* p=(const uint8_t*)map.pData + (size_t)(td.Height/2)*map.RowPitch + (size_t)(td.Width/2)*4;
    out[0]=p[0];out[1]=p[1];out[2]=p[2];out[3]=p[3];
    ctx->Unmap(stage.Get(),0);
    return true;
}

int main() {
    try {
        auto ctx = wdy::D3d11Context::create();
        auto* dev = ctx->device(); auto* dc = ctx->context();
        auto fsr = wdy::FsrPipeline::create(dev);
        std::printf("FSR shaders compiled: vs=%p easu=%p rcas=%p\n",
                    (void*)fsr.vertex(), (void*)fsr.easu(), (void*)fsr.rcas());
        auto nv12 = make_nv12(dev, 8, 8, 235, 128, 128);
        EXPECT(nv12 != nullptr, "create NV12");

        // Crop cbuffer (b0) for EASU: uv_scale=1, uv_offset=0
        D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth=16; cbd.Usage=D3D11_USAGE_DEFAULT; cbd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        ComPtr<ID3D11Buffer> crop_cb;
        EXPECT(SUCCEEDED(dev->CreateBuffer(&cbd,nullptr,&crop_cb)), "crop cbuffer");
        float crop[4] = {1,1,0,0};
        dc->UpdateSubresource(crop_cb.Get(),0,nullptr,crop,0,0);

        // Fsr cbuffer (b1): tex_size, dst_size
        ComPtr<ID3D11Buffer> fsr_cb;
        EXPECT(SUCCEEDED(dev->CreateBuffer(&cbd,nullptr,&fsr_cb)), "fsr cbuffer");
        float fsc[4] = {8.0f, 8.0f, 16.0f, 16.0f};
        dc->UpdateSubresource(fsr_cb.Get(),0,nullptr,fsc,0,0);

        // Plane SRVs on the NV12 texture (like shader_pipeline direct path).
        auto sp = wdy::Nv12ShaderPipeline::create(dev);
        auto views = sp.prepare_planes(dev, dc, nv12.Get(), 0);

        // EASU -> 16x16 BGRA target.
        auto easu_target = make_bgra_target(dev, 16, 16);
        ComPtr<ID3D11RenderTargetView> easu_rtv;
        EXPECT(SUCCEEDED(dev->CreateRenderTargetView(easu_target.Get(),nullptr,&easu_rtv)), "easu rtv");
        D3D11_VIEWPORT vp{}; vp.Width=16; vp.Height=16; vp.MaxDepth=1;
        const float clear[4]={0,0,0,0};
        dc->ClearRenderTargetView(easu_rtv.Get(), clear);
        dc->OMSetRenderTargets(1, easu_rtv.GetAddressOf(), nullptr);
        dc->RSSetViewports(1,&vp);
        dc->VSSetShader(fsr.vertex(),nullptr,0);
        dc->PSSetShader(fsr.easu(),nullptr,0);
        ID3D11ShaderResourceView* srvs[2] = {views.luma.Get(), views.chroma.Get()};
        dc->PSSetShaderResources(0,2,srvs);
        ID3D11SamplerState* samp = fsr.sampler();
        dc->PSSetSamplers(0,1,&samp);
        ID3D11Buffer* cbs[2] = {crop_cb.Get(), fsr_cb.Get()};
        dc->PSSetConstantBuffers(0,2,cbs);
        dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dc->Draw(3,0);
        uint8_t px[4]{};
        EXPECT(read_center(dev,dc,easu_target.Get(),px), "read easu");
        std::printf("EASU white -> BGRA(%d,%d,%d)\n",px[0],px[1],px[2]);
        EXPECT(px[0]>240 && px[1]>240 && px[2]>240, "EASU keeps white");

        // RCAS -> sharpen into the same-size target.
        auto rcas_target = make_bgra_target(dev, 16, 16);
        ComPtr<ID3D11RenderTargetView> rcas_rtv;
        EXPECT(SUCCEEDED(dev->CreateRenderTargetView(rcas_target.Get(),nullptr,&rcas_rtv)), "rcas rtv");
        ComPtr<ID3D11ShaderResourceView> easu_srv;
        EXPECT(SUCCEEDED(dev->CreateShaderResourceView(easu_target.Get(),nullptr,&easu_srv)), "easu srv");
        dc->ClearRenderTargetView(rcas_rtv.Get(), clear);
        dc->OMSetRenderTargets(1, rcas_rtv.GetAddressOf(), nullptr);
        dc->PSSetShader(fsr.rcas(),nullptr,0);
        ID3D11ShaderResourceView* rcas_in[1] = {easu_srv.Get()};
        dc->PSSetShaderResources(0,1,rcas_in);
        dc->PSSetConstantBuffers(1,1,fsr_cb.GetAddressOf());
        dc->Draw(3,0);
        EXPECT(read_center(dev,dc,rcas_target.Get(),px), "read rcas");
        std::printf("RCAS white -> BGRA(%d,%d,%d)\n",px[0],px[1],px[2]);
        EXPECT(px[0]>240 && px[1]>240 && px[2]>240, "RCAS keeps white");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n",e.what()); ++fails;
    }
    std::printf("L6b FSR PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}
