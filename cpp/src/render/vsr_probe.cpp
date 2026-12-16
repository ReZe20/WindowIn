// L3c probe: vendor VSR extension (NVIDIA RTX VSR / Intel VSR) and mode
// degradation. Headless composition swapchain + synthetic NV12 frame; no
// window, no GUI. On this NVIDIA box the RTX VSR extension path is exercised
// for real (driver accepts or rejects the stream extension).
#include "render/d3d11_renderer.h"

#include <algorithm>
#include <cstdio>
#include <vector>

int main() {
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto ctx = wdy::D3d11Context::create();
        DXGI_RATIONAL fps{30, 1};
        auto r = wdy::D3d11Renderer::create_for_composition(*ctx, 640, 480, 320, 240, fps);
        std::printf("adapter vendor: %04x\n", r.adapter_vendor());
        EXPECT(r.adapter_vendor() != 0, "adapter vendor known");
        EXPECT(r.has_shader_path(), "default render path is shader");

        D3D11_TEXTURE2D_DESC td{};
        td.Width = 320; td.Height = 240; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        // VP input views require BIND_DECODER (real D3D11VA decoder textures have it).
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER;
        std::vector<uint8_t> data(320 * 240 * 3 / 2, 128);
        std::fill(data.begin(), data.begin() + 320 * 240, 200);
        D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = data.data(); init.SysMemPitch = 320;
        wdy::ComPtr<ID3D11Texture2D> tex;
        EXPECT(SUCCEEDED(ctx->device()->CreateTexture2D(&td, &init, &tex)), "create synthetic NV12");
        r.render_offscreen(tex.Get(), 0);

        if (r.adapter_vendor() == 0x10DE) {
            // Mode 2 on NVIDIA = RTX VSR driver extension on the video processor.
            r.set_super_resolution(2, 0.0f);
            std::printf("mode 2: vendor_ext=%d shader=%d fsr=%d\n",
                        (int)r.vendor_extension(), (int)r.has_shader_path(), (int)r.has_fsr());
            EXPECT(r.sr_mode() == 2, "mode 2 recorded");
            EXPECT(r.vendor_extension(), "NVIDIA RTX VSR extension attached");
            EXPECT(!r.has_shader_path(), "vendor VSR drops shader path");
            EXPECT(!r.has_fsr(), "vendor VSR does not use FSR");
            r.render_offscreen(tex.Get(), 0);

            // Resize rebuilds the processor: the extension must be re-attached.
            r.resize(800, 600);
            EXPECT(r.vendor_extension(), "extension re-attached after resize");
            r.render_offscreen(tex.Get(), 0);

            // Mode 3 on NVIDIA = wrong vendor -> clears extension, FSR fallback.
            r.set_super_resolution(3, 0.0f);
            EXPECT(!r.vendor_extension(), "wrong-vendor VSR clears extension");
            EXPECT(r.has_fsr(), "wrong-vendor VSR degrades to FSR");
            r.render_offscreen(tex.Get(), 0);

            r.set_super_resolution(1, 0.0f);
            EXPECT(r.has_fsr(), "mode 1 = FSR path"); // shader_path stays built (fsr wins at render)
            r.render_offscreen(tex.Get(), 0);

            r.set_super_resolution(4, 0.0f);
            EXPECT(r.has_anime4k() && !r.has_fsr(), "mode 4 = Anime4K efficiency");
            r.render_offscreen(tex.Get(), 0);

            r.set_super_resolution(0, 0.0f);
            EXPECT(!r.vendor_extension() && !r.has_fsr() && !r.has_anime4k(),
                   "mode 0 clears all effects");
            EXPECT(r.has_shader_path(), "mode 0 restores shader path");
            r.render_offscreen(tex.Get(), 0);

            // --- fixed scale: SR target = crop*scale regardless of viewport ---
            r.set_super_resolution(2, 2.0f);
            EXPECT(r.has_vsr_chain(), "fixed scale builds target-sized vsr chain");
            EXPECT(r.vendor_extension(), "fixed scale extension attached");
            auto tsz = r.vsr_target_size();
            std::printf("fixed 2x target: %ux%u\n", tsz.first, tsz.second);
            EXPECT(tsz.first == 640 && tsz.second == 480, "fixed 2x target = 320x240*2");
            r.render_offscreen(tex.Get(), 0);
            // Shrink the viewport below the source size: auto would give up,
            // fixed keeps the target-sized chain and blits it down.
            r.resize(200, 150);
            EXPECT(r.has_vsr_chain() && r.vendor_extension(),
                   "fixed scale vsr chain survives viewport downsize");
            tsz = r.vsr_target_size();
            EXPECT(tsz.first == 640 && tsz.second == 480,
                   "fixed scale target unchanged by viewport");
            r.render_offscreen(tex.Get(), 0);
            // Auto: chain cleared, viewport-driven processor path again.
            r.set_super_resolution(2, 0.0f);
            EXPECT(!r.has_vsr_chain(), "auto clears fixed-scale chain");
            EXPECT(r.vendor_extension(), "auto re-attaches extension on viewport processor");
            r.render_offscreen(tex.Get(), 0);

            // FSR fixed scale must run even when the viewport is smaller.
            r.set_super_resolution(1, 2.0f);
            EXPECT(r.has_fsr(), "fixed scale fsr enabled");
            r.render_offscreen(tex.Get(), 0);
            r.set_super_resolution(0, 0.0f);
            r.render_offscreen(tex.Get(), 0);
        } else {
            r.set_super_resolution(2, 0.0f);
            EXPECT(r.has_fsr() && !r.vendor_extension(),
                   "non-NVIDIA mode 2 degrades to FSR");
            r.render_offscreen(tex.Get(), 0);
        }
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    std::printf("L3c VSR PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
