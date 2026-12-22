// L3a offscreen shader probe: render a KNOWN NV12 frame through the shader
// path into an offscreen BGRA RTV, read pixels back, assert BT.709 conversion.
// No window, no swapchain, no present.
#include "render/shader_pipeline.h"
#include "decode/d3d11_context.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using Microsoft::WRL::ComPtr;

static bool approx(uint8_t got, int want, int tol = 3) {
    return (int)got >= want - tol && (int)got <= want + tol;
}

// Fill a WxH NV12 texture value. RowPitch=W; UV plane starts at Y+W*H,
// has H/2 rows of W bytes (interleaved U,V).
static ComPtr<ID3D11Texture2D> make_nv12(ID3D11Device* dev, uint32_t w, uint32_t h,
                                         uint8_t y, uint8_t u, uint8_t v) {
    std::vector<uint8_t> data((size_t)w * h * 3 / 2);
    std::fill(data.begin(), data.begin() + w * h, y);
    size_t off = (size_t)w * h;
    for (size_t i = 0; i < (size_t)w * h / 2; i += 2) {
        data[off + i] = u;
        data[off + i + 1] = v;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE; // shader-readable to exercise direct path
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = data.data();
    init.SysMemPitch = w;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;
    return tex;
}

// Read back the center pixel of an offscreen BGRA texture via a staging copy.
static bool read_pixel(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                       ID3D11Texture2D* src, uint8_t out[4]) {
    D3D11_TEXTURE2D_DESC td{}; src->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stage))) return false;
    ctx->CopyResource(stage.Get(), src);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
    uint32_t x = td.Width / 2, yy = td.Height / 2;
    const uint8_t* p = (const uint8_t*)map.pData + (size_t)yy * map.RowPitch + (size_t)x * 4;
    out[0]=p[0]; out[1]=p[1]; out[2]=p[2]; out[3]=p[3];
    ctx->Unmap(stage.Get(), 0);
    return true;
}

int main() {
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto ctx = wdy::D3d11Context::create();
        auto* dev = ctx->device();
        auto* dc = ctx->context();
        auto pipe = wdy::Nv12ShaderPipeline::create(dev);
        std::printf("shader compiled: vs=%p ps=%p\n", (void*)pipe.vertex(), (void*)pipe.pixel());

        const uint32_t W = 8, H = 8;
        // Offscreen BGRA render target.
        D3D11_TEXTURE2D_DESC rtd{};
        rtd.Width = W; rtd.Height = H; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT;
        rtd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> rt_tex;
        EXPECT(SUCCEEDED(dev->CreateTexture2D(&rtd, nullptr, &rt_tex)), "create RT texture");
        ComPtr<ID3D11RenderTargetView> rtv;
        EXPECT(SUCCEEDED(dev->CreateRenderTargetView(rt_tex.Get(), nullptr, &rtv)), "create RTV");

        D3D11_VIEWPORT vp{};
        vp.TopLeftX = 0; vp.TopLeftY = 0; vp.Width = W; vp.Height = H;
        vp.MinDepth = 0; vp.MaxDepth = 1;

        // Case 1: white (Y=235, U=V=128) -> BGRA 255,255,255.
        {
            auto nv12 = make_nv12(dev, W, H, 235, 128, 128);
            EXPECT(nv12 != nullptr, "create white NV12");
            auto views = pipe.prepare_planes(dev, dc, nv12.Get(), 0);
            pipe.render(dc, rtv.Get(), views, vp, 0, 0, 0, 0);
            uint8_t px[4]{};
            EXPECT(read_pixel(dev, dc, rt_tex.Get(), px), "read back white");
            std::printf("white -> BGRA(%d,%d,%d,%d)\n", px[0],px[1],px[2],px[3]);
            EXPECT(approx(px[0],255) && approx(px[1],255) && approx(px[2],255), "white maps to RGB 255");
        }
        // Case 2: black (Y=16, U=V=128) -> BGRA 0,0,0.
        {
            auto nv12 = make_nv12(dev, W, H, 16, 128, 128);
            EXPECT(nv12 != nullptr, "create black NV12");
            auto views = pipe.prepare_planes(dev, dc, nv12.Get(), 0);
            pipe.render(dc, rtv.Get(), views, vp, 0, 0, 0, 0);
            uint8_t px[4]{};
            EXPECT(read_pixel(dev, dc, rt_tex.Get(), px), "read back black");
            std::printf("black -> BGRA(%d,%d,%d,%d)\n", px[0],px[1],px[2],px[3]);
            EXPECT(approx(px[0],0) && approx(px[1],0) && approx(px[2],0), "black maps to RGB 0");
        }
        // Case 3: pure red. BT.709 limited: V gives red. Y=81,U=90,V=240 ~ red-ish.
        // Use a known vector: Y=81 U=90 V=240 -> approx (255,0,0).
        {
            auto nv12 = make_nv12(dev, W, H, 81, 90, 240);
            EXPECT(nv12 != nullptr, "create red NV12");
            auto views = pipe.prepare_planes(dev, dc, nv12.Get(), 0);
            pipe.render(dc, rtv.Get(), views, vp, 0, 0, 0, 0);
            uint8_t px[4]{};
            EXPECT(read_pixel(dev, dc, rt_tex.Get(), px), "read back red");
            std::printf("red -> BGRA(%d,%d,%d,%d)\n", px[0],px[1],px[2],px[3]);
            EXPECT(px[2] > 180 && px[0] < 80 && px[1] < 80, "red channel dominant");
        }
        for (UINT slot = 0; slot < 2; ++slot) {
            ComPtr<ID3D11ShaderResourceView> bound;
            dc->PSGetShaderResources(slot, 1, &bound);
            EXPECT(!bound, "shared context released the NV12 plane after drawing");
        }
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    std::printf("L3a SHADER PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
