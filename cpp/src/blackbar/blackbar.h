// B2-Lite block statistics + luma tightening (C++ port of rust blackbar/).
// Pure logic: no D3D11, no FFmpeg -- unit-testable on synthetic planes.
#pragma once

#include <cstdint>
#include <vector>

namespace wdy {

// Rectangle in source pixels, top-left origin.
struct ContentRect {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    static ContentRect full(uint32_t w, uint32_t h) { return {0, 0, w, h}; }
    bool is_full_frame(uint32_t sw, uint32_t sh) const {
        return x == 0 && y == 0 && width >= sw && height >= sh;
    }
    ContentRect union_with(const ContentRect& o) const;
    // Scales to another source resolution (ceil for dims to avoid 1px bars).
    bool scale_to(uint32_t sw, uint32_t sh, uint32_t tw, uint32_t th, ContentRect& out) const;
};

struct B2LiteConfig {
    uint32_t source_width = 0, source_height = 0;
    float roi_threshold_pct = 5.0f;
    uint64_t min_frames = 3;
    static B2LiteConfig make(uint32_t w, uint32_t h);
};

// Accumulates row/column activity over accepted frames, then yields a
// 16x16-block-aligned coarse content rect.
class B2LiteAccumulator {
public:
    static B2LiteAccumulator create(const B2LiteConfig& config); // throws on zero source
    static B2LiteAccumulator from_activity(const B2LiteConfig& config,
                                           const std::vector<float>& row_pct,
                                           const std::vector<float>& column_pct);
    static B2LiteAccumulator from_counts(const B2LiteConfig& config,
                                         const std::vector<uint64_t>& row_counts,
                                         const std::vector<uint64_t>& column_counts,
                                         uint64_t frames);
    void accept_frame(const uint8_t* cu_type, size_t count); // throws on grid mismatch
    std::vector<float> row_activity_pct() const;
    std::vector<float> column_activity_pct() const;
    bool content_rect(ContentRect& out) const;
    uint32_t mb_width() const { return mb_width_; }
    uint32_t mb_height() const { return mb_height_; }
    uint64_t frames() const { return frames_; }
    const B2LiteConfig& config() const { return config_; }

private:
    B2LiteConfig config_{};
    uint32_t mb_width_ = 0, mb_height_ = 0;
    uint64_t frames_ = 0;
    std::vector<uint64_t> row_dirty_, column_dirty_;
};

// Tightly packed 8-bit luma plane (non-owning).
struct LumaPlane {
    const uint8_t* data = nullptr;
    uint32_t width = 0, height = 0;
    size_t stride = 0;
    bool valid() const;
    uint8_t at(uint32_t x, uint32_t y) const { return data[(size_t)y * stride + x]; }
};

// Refines `coarse` by trimming rows/cols whose sampled pixels are mostly dark.
bool tighten_content_rect(const ContentRect& coarse, const LumaPlane& luma,
                          uint8_t threshold, float dark_fraction, ContentRect& out);
// Bounding box of every pixel brighter than `threshold` in a max-luma plane.
bool detect_content_rect_luma_max(const LumaPlane& luma, uint8_t threshold, ContentRect& out);
bool detect_content_rect_luma(const LumaPlane& luma, uint8_t threshold,
                              float dark_fraction, ContentRect& out);

} // namespace wdy
