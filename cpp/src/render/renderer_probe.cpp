// L3b probe: composition swapchain renderer headless smoke (no HWND, no GUI).
// Composition swap chains do not need a window; we exercise create/resize/
// source-rect/matrix/offscreen-render and assert no D3D11 errors.
// On-screen appearance still needs the C# host F5 test (out of scope here).
#include "render/d3d11_renderer.h"

#include <algorithm>
#include <cstdio>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: renderer_probe <video-file>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto ctx = wdy::D3d11Context::create();
        DXGI_RATIONAL fps{30, 1};
        auto renderer = wdy::D3d11Renderer::create_for_composition(*ctx, 640, 480, 320, 240, fps);
        std::printf("composition swapchain created\n");
        auto sz = renderer.output_size();
        EXPECT(sz.first == 640 && sz.second == 480, "initial output size");
        renderer.set_matrix_transform(1.5f, 1.0f);
        renderer.set_source_rect(0, 0, 0, 0); // full frame
        renderer.resize(800, 600);
        sz = renderer.output_size();
        EXPECT(sz.first == 800 && sz.second == 600, "output size after resize");
        std::printf("resize -> %ux%u\n", sz.first, sz.second);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = 320; td.Height = 240; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<uint8_t> data(320*240*3/2, 128);
        std::fill(data.begin(), data.begin()+320*240, 200);
        D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = data.data(); init.SysMemPitch = 320;
        wdy::ComPtr<ID3D11Texture2D> tex;
        EXPECT(SUCCEEDED(ctx->device()->CreateTexture2D(&td, &init, &tex)), "create synthetic NV12");
        renderer.render_offscreen(tex.Get(), 0);
        renderer.set_source_rect(0, 0, 160, 120); // crop -> shader uv_scale path
        renderer.render_offscreen(tex.Get(), 0);
        std::printf("offscreen render (full + cropped) OK\n");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    std::printf("L3b RENDERER PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
