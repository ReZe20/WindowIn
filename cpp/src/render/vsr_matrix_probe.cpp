// L3d probe: for which input sizes does the NVIDIA driver accept the RTX VSR
// stream extension? Builds one renderer per size, attaches the extension and
// does one offscreen VideoProcessorBlt. Informational table; PASS as long as
// nothing throws unexpectedly.
#include "render/d3d11_renderer.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {
struct Case { uint32_t w, h; const char* label; };

bool run_case(uint32_t w, uint32_t h, const char* label, bool* vsr_ok, bool* blt_ok) {
    *vsr_ok = false; *blt_ok = false;
    auto ctx = wdy::D3d11Context::create();
    auto r = wdy::D3d11Renderer::create_for_composition(*ctx, 640, 480, w, h, DXGI_RATIONAL{30, 1});
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
    std::vector<uint8_t> data((size_t)w * h * 3 / 2, 128);
    std::fill(data.begin(), data.begin() + (size_t)w * h, 200);
    D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = data.data(); init.SysMemPitch = w;
    wdy::ComPtr<ID3D11Texture2D> tex;
    if (FAILED(ctx->device()->CreateTexture2D(&td, &init, &tex))) return false;
    r.set_super_resolution(2, 0.0f);
    *vsr_ok = r.vendor_extension();
    r.render_offscreen(tex.Get(), 0);
    *blt_ok = true;
    return true;
}
} // namespace

int main() {
    const Case cases[] = {
        {640, 360, "360p"},
        {854, 480, "480p"},
        {1280, 720, "720p"},
        {1920, 1080, "1080p"},
        {1080, 1920, "1080x1920 portrait"},
        {720, 1280, "720x1280 portrait"},
        {1080, 1468, "1080x1468"},
        {2400, 1080, "2400x1080"},
        {2560, 1440, "1440p"},
        {3840, 2160, "4K"},
        {4096, 2160, "4096x2160"},
    };
    int fails = 0;
    std::printf("%-18s %-11s %-8s %s\n", "input", "size", "vsr_ext", "blt");
    for (const auto& c : cases) {
        bool vsr = false, blt = false;
        try {
            if (!run_case(c.w, c.h, c.label, &vsr, &blt)) {
                std::printf("%-18s %ux%-8u %-8s %s\n", c.label, c.w, c.h, "tex-fail", "-");
                ++fails;
                continue;
            }
            std::printf("%-18s %ux%-8u %-8s %s\n", c.label, c.w, c.h,
                        vsr ? "YES" : "no", blt ? "ok" : "FAIL");
            if (!blt) ++fails;
        } catch (const std::exception& e) {
            std::printf("%-18s %ux%-8u EXC %s\n", c.label, c.w, c.h, e.what());
            ++fails;
        }
    }
    std::printf("L3d VSR MATRIX PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
