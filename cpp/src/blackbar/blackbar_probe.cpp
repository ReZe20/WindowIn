// L5a probe: B2-Lite + luma unit tests (mirrors rust blackbar tests).
#include "blackbar/blackbar.h"

#include <cstdio>
#include <vector>

static int fails = 0;
#define EXPECT_EQ(a,b,m) do{ if(!((a)==(b))){ printf("  FAIL: %s\n",m); ++fails;} }while(0)
#define EXPECT_TRUE(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)

int main() {
    using namespace wdy;
    // 1. coarse bars from synthetic 4x4 grid (64x64 source).
    {
        auto cfg = B2LiteConfig::make(64, 64); cfg.min_frames = 1;
        auto acc = B2LiteAccumulator::create(cfg);
        std::vector<uint8_t> cells(16, 2);
        for (int i = 4; i < 12; ++i) cells[i] = 1;
        acc.accept_frame(cells.data(), cells.size());
        ContentRect r{};
        EXPECT_TRUE(acc.content_rect(r), "grid: rect present");
        EXPECT_EQ(r.x, 0u, "grid x"); EXPECT_EQ(r.y, 16u, "grid y");
        EXPECT_EQ(r.width, 64u, "grid w"); EXPECT_EQ(r.height, 32u, "grid h");
    }
    // 2. offline activity matches B2 probe box (576x1030, rows 21..=42).
    {
        std::vector<float> rows(65, 1.2f);
        for (int i = 21; i <= 42; ++i) rows[i] = 12.0f;
        std::vector<float> cols(36, 12.0f);
        auto cfg = B2LiteConfig::make(576, 1030); cfg.min_frames = 1;
        auto acc = B2LiteAccumulator::from_activity(cfg, rows, cols);
        ContentRect r{};
        EXPECT_TRUE(acc.content_rect(r), "activity: rect");
        EXPECT_EQ(r.x, 0u, "activity x"); EXPECT_EQ(r.y, 336u, "activity y");
        EXPECT_EQ(r.width, 576u, "activity w"); EXPECT_EQ(r.height, 352u, "activity h");
    }
    // 3. full frame reported as full.
    {
        auto cfg = B2LiteConfig::make(32, 32); cfg.min_frames = 1;
        auto acc = B2LiteAccumulator::create(cfg);
        std::vector<uint8_t> cells(4, 1);
        acc.accept_frame(cells.data(), cells.size());
        ContentRect r{};
        EXPECT_TRUE(acc.content_rect(r), "full: rect");
        EXPECT_TRUE(r.is_full_frame(32, 32), "full: is_full_frame");
    }
    // 4. scale coarse box 576x1030 -> 1080x1930.
    {
        ContentRect in{0, 336, 576, 352}, out{};
        EXPECT_TRUE(in.scale_to(576, 1030, 1080, 1930, out), "scale: ok");
        EXPECT_EQ(out.x, 0u, "scale x"); EXPECT_EQ(out.y, 630u, "scale y");
        EXPECT_EQ(out.width, 1080u, "scale w"); EXPECT_EQ(out.height, 660u, "scale h");
    }
    // 5. tight 540p box -> 1080p reference crop.
    {
        ContentRect in{0, 352, 576, 324}, out{};
        EXPECT_TRUE(in.scale_to(576, 1030, 1080, 1930, out), "tight scale ok");
        EXPECT_EQ(out.x, 0u, "tight x"); EXPECT_EQ(out.y, 660u, "tight y");
        EXPECT_EQ(out.width, 1080u, "tight w"); EXPECT_EQ(out.height, 608u, "tight h");
    }
    // 6. max luma keeps a bright pixel seen in any frame.
    {
        uint32_t W = 16, H = 16;
        std::vector<uint8_t> data(W*H, 0);
        data[4*W + 5] = 200;
        LumaPlane p{data.data(), W, H, W};
        ContentRect r{};
        EXPECT_TRUE(detect_content_rect_luma_max(p, 24, r), "luma max: rect");
        EXPECT_EQ(r.x, 5u, "luma max x"); EXPECT_EQ(r.y, 4u, "luma max y");
        EXPECT_EQ(r.width, 1u, "luma max w"); EXPECT_EQ(r.height, 1u, "luma max h");
    }
    // 7. max luma never crops a bright pixel at either end.
    {
        uint32_t W = 16, H = 16;
        std::vector<uint8_t> data(W*H, 0);
        data[0] = 200; data[15*W + 15] = 200;
        LumaPlane p{data.data(), W, H, W};
        ContentRect r{};
        EXPECT_TRUE(detect_content_rect_luma_max(p, 24, r), "luma ends: rect");
        EXPECT_EQ(r.x, 0u, "luma ends x"); EXPECT_EQ(r.y, 0u, "luma ends y");
        EXPECT_EQ(r.width, 16u, "luma ends w"); EXPECT_EQ(r.height, 16u, "luma ends h");
    }
    // 8. tighten trims black bars inside coarse box.
    {
        uint32_t W = 64, H = 64;
        std::vector<uint8_t> data(W*H, 0);
        for (uint32_t y = 16; y < 48; ++y) for (uint32_t x = 8; x < 56; ++x) data[y*W+x] = 200;
        LumaPlane p{data.data(), W, H, W};
        ContentRect coarse{0,0,64,64}, r{};
        EXPECT_TRUE(tighten_content_rect(coarse, p, 24, 0.98f, r), "tighten: rect");
        EXPECT_EQ(r.x, 8u, "tighten x"); EXPECT_EQ(r.y, 16u, "tighten y");
        EXPECT_EQ(r.width, 48u, "tighten w"); EXPECT_EQ(r.height, 32u, "tighten h");
    }
    // 9. keeps coarse box when content touches its edges.
    {
        uint32_t W = 32, H = 32;
        std::vector<uint8_t> data(W*H, 200);
        LumaPlane p{data.data(), W, H, W};
        ContentRect coarse{4,4,24,24}, r{};
        EXPECT_TRUE(tighten_content_rect(coarse, p, 24, 0.98f, r), "touch: rect");
        EXPECT_EQ(r.x, 4u, "touch x"); EXPECT_EQ(r.y, 4u, "touch y");
        EXPECT_EQ(r.width, 24u, "touch w"); EXPECT_EQ(r.height, 24u, "touch h");
    }
    // 10. rejects grid mismatch.
    {
        auto cfg = B2LiteConfig::make(64, 64);
        auto acc = B2LiteAccumulator::create(cfg);
        bool threw = false;
        try { uint8_t bad[3] = {1,1,1}; acc.accept_frame(bad, 3); } catch (...) { threw = true; }
        EXPECT_TRUE(threw, "grid mismatch throws");
    }
    printf("L5a BLACKBAR PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}
