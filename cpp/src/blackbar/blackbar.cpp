// B2-Lite + luma tightening implementation. Keep comments ASCII.
#include "blackbar/blackbar.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace wdy {

ContentRect ContentRect::union_with(const ContentRect& o) const {
    uint32_t nx = std::min(x, o.x), ny = std::min(y, o.y);
    uint32_t nr = std::max(x + width, o.x + o.width);
    uint32_t nb = std::max(y + height, o.y + o.height);
    return {nx, ny, nr - nx, nb - ny};
}

bool ContentRect::scale_to(uint32_t sw, uint32_t sh, uint32_t tw, uint32_t th, ContentRect& out) const {
    if (!sw || !sh || !tw || !th) return false;
    float sx = (float)tw / (float)sw, sy = (float)th / (float)sh;
    uint32_t nx = (uint32_t)std::lround((double)x * sx);
    uint32_t ny = (uint32_t)std::lround((double)y * sy);
    uint32_t nw = (uint32_t)std::ceil((double)width * sx);
    uint32_t nh = (uint32_t)std::ceil((double)height * sy);
    out.x = std::min(nx, tw);
    out.y = std::min(ny, th);
    out.width = std::min(nw, tw - out.x);
    out.height = std::min(nh, th - out.y);
    return true;
}

B2LiteConfig B2LiteConfig::make(uint32_t w, uint32_t h) {
    B2LiteConfig c;
    c.source_width = w; c.source_height = h;
    c.roi_threshold_pct = 5.0f; c.min_frames = 3;
    return c;
}

B2LiteAccumulator B2LiteAccumulator::create(const B2LiteConfig& config) {
    if (!config.source_width || !config.source_height)
        throw std::runtime_error("B2-Lite source dimensions must be non-zero");
    B2LiteAccumulator a;
    a.config_ = config;
    a.mb_width_ = (config.source_width + 15) / 16;
    a.mb_height_ = (config.source_height + 15) / 16;
    a.row_dirty_.assign(a.mb_height_, 0);
    a.column_dirty_.assign(a.mb_width_, 0);
    return a;
}

B2LiteAccumulator B2LiteAccumulator::from_activity(const B2LiteConfig& config,
        const std::vector<float>& row_pct, const std::vector<float>& column_pct) {
    auto a = create(config);
    if (row_pct.size() != a.mb_height_ || column_pct.size() != a.mb_width_)
        throw std::runtime_error("B2-Lite grid mismatch (activity)");
    a.frames_ = 1;
    for (size_t i = 0; i < row_pct.size(); ++i)
        a.row_dirty_[i] = (uint64_t)std::lround(std::max(0.0f, row_pct[i]) * a.mb_width_ / 100.0f);
    for (size_t i = 0; i < column_pct.size(); ++i)
        a.column_dirty_[i] = (uint64_t)std::lround(std::max(0.0f, column_pct[i]) * a.mb_height_ / 100.0f);
    return a;
}

B2LiteAccumulator B2LiteAccumulator::from_counts(const B2LiteConfig& config,
        const std::vector<uint64_t>& row_counts, const std::vector<uint64_t>& column_counts,
        uint64_t frames) {
    auto a = create(config);
    if (frames == 0) throw std::runtime_error("B2-Lite counts need frames > 0");
    if (row_counts.size() != a.mb_height_ || column_counts.size() != a.mb_width_)
        throw std::runtime_error("B2-Lite grid mismatch (counts)");
    a.frames_ = frames;
    a.row_dirty_ = row_counts;
    a.column_dirty_ = column_counts;
    return a;
}

void B2LiteAccumulator::accept_frame(const uint8_t* cu_type, size_t count) {
    size_t expected = (size_t)mb_width_ * mb_height_;
    if (count != expected) throw std::runtime_error("B2-Lite grid mismatch (frame)");
    for (uint32_t y = 0; y < mb_height_; ++y) {
        size_t off = (size_t)y * mb_width_;
        for (uint32_t x = 0; x < mb_width_; ++x) {
            if (cu_type[off + x] != 2) { // 2 = Skip
                row_dirty_[y]++;
                column_dirty_[x]++;
            }
        }
    }
    frames_++;
}

std::vector<float> B2LiteAccumulator::row_activity_pct() const {
    std::vector<float> out(mb_height_, 0.0f);
    if (!frames_) return out;
    double denom = (double)(frames_ * mb_width_);
    for (size_t i = 0; i < row_dirty_.size(); ++i)
        out[i] = (float)((double)row_dirty_[i] * 100.0 / denom);
    return out;
}
std::vector<float> B2LiteAccumulator::column_activity_pct() const {
    std::vector<float> out(mb_width_, 0.0f);
    if (!frames_) return out;
    double denom = (double)(frames_ * mb_height_);
    for (size_t i = 0; i < column_dirty_.size(); ++i)
        out[i] = (float)((double)column_dirty_[i] * 100.0 / denom);
    return out;
}

bool B2LiteAccumulator::content_rect(ContentRect& out) const {
    if (frames_ < std::max<uint64_t>(config_.min_frames, 1)) return false;
    auto rows = row_activity_pct();
    auto cols = column_activity_pct();
    float th = config_.roi_threshold_pct;
    auto active = [th](float v) { return th <= 0.0f ? v > 0.0f : v >= th; };
    int first_row = -1, last_row = -1, first_col = -1, last_col = -1;
    for (size_t i = 0; i < rows.size(); ++i) if (active(rows[i])) { first_row = (int)i; break; }
    for (size_t i = rows.size(); i-- > 0;) if (active(rows[i])) { last_row = (int)i; break; }
    for (size_t i = 0; i < cols.size(); ++i) if (active(cols[i])) { first_col = (int)i; break; }
    for (size_t i = cols.size(); i-- > 0;) if (active(cols[i])) { last_col = (int)i; break; }
    if (first_row < 0 || last_row < 0 || first_col < 0 || last_col < 0) return false;
    uint32_t x = (uint32_t)first_col * 16;
    uint32_t y = (uint32_t)first_row * 16;
    uint32_t right = std::min(((uint32_t)last_col + 1) * 16, config_.source_width);
    uint32_t bottom = std::min(((uint32_t)last_row + 1) * 16, config_.source_height);
    out = {x, y, right - x, bottom - y};
    return true;
}

bool LumaPlane::valid() const {
    return width > 0 && height > 0 && stride >= width && data &&
           stride * (size_t)height <= (size_t)-1; // overflow guard; real bounds by caller
}

bool tighten_content_rect(const ContentRect& coarse, const LumaPlane& luma,
                          uint8_t threshold, float dark_fraction, ContentRect& out) {
    if (!luma.valid()) return false;
    uint32_t left = std::min(coarse.x, luma.width);
    uint32_t top = std::min(coarse.y, luma.height);
    uint32_t right = std::min(coarse.x + coarse.width, luma.width);
    uint32_t bottom = std::min(coarse.y + coarse.height, luma.height);
    if (right <= left || bottom <= top) return false;

    auto is_dark_run = [&](const std::vector<uint8_t>& v) {
        if (v.empty()) return true;
        size_t dark = 0;
        for (auto b : v) if (b <= threshold) ++dark;
        return (float)dark / (float)v.size() >= dark_fraction;
    };
    auto row_dark = [&](uint32_t y) {
        std::vector<uint8_t> v; v.reserve(right - left);
        for (uint32_t x = left; x < right; ++x) v.push_back(luma.at(x, y));
        return is_dark_run(v);
    };
    auto col_dark = [&](uint32_t x) {
        std::vector<uint8_t> v; v.reserve(bottom - top);
        for (uint32_t y = top; y < bottom; ++y) v.push_back(luma.at(x, y));
        return is_dark_run(v);
    };

    uint32_t nt = top, nb = bottom, nl = left, nr = right;
    while (nt < nb && row_dark(nt)) ++nt;
    while (nb > nt && row_dark(nb - 1)) --nb;
    while (nl < nr && col_dark(nl)) ++nl;
    while (nr > nl && col_dark(nr - 1)) --nr;

    // Bottom transition row absorption (only bottom, never the top content row).
    if (nb < bottom) {
        uint32_t tr = nb > 0 ? nb - 1 : 0;
        uint32_t sum = 0, count = 0, dark = 0;
        for (uint32_t x = nl; x < nr; ++x) { uint8_t v = luma.at(x, tr); sum += v; ++count; if (v <= threshold) ++dark; }
        if (count) {
            float mean = (float)sum / (float)count;
            float dark_frac = (float)dark / (float)count;
            if (mean < 150.0f && dark_frac < 0.4f) nb = nb > 0 ? nb - 1 : 0;
        }
    }
    if (nr <= nl || nb <= nt) return false;
    out = {nl, nt, nr - nl, nb - nt};
    return true;
}

bool detect_content_rect_luma_max(const LumaPlane& luma, uint8_t threshold, ContentRect& out) {
    if (!luma.valid()) return false;
    auto row_dark = [&](uint32_t y) {
        for (uint32_t x = 0; x < luma.width; ++x) if (luma.at(x, y) > threshold) return false;
        return true;
    };
    auto col_dark = [&](uint32_t x) {
        for (uint32_t y = 0; y < luma.height; ++y) if (luma.at(x, y) > threshold) return false;
        return true;
    };
    uint32_t top = 0, bottom = luma.height, left = 0, right = luma.width;
    while (top < luma.height && row_dark(top)) ++top;
    while (bottom > top && row_dark(bottom - 1)) --bottom;
    while (left < luma.width && col_dark(left)) ++left;
    while (right > left && col_dark(right - 1)) --right;
    if (right <= left || bottom <= top) return false;
    out = {left, top, right - left, bottom - top};
    return true;
}

bool detect_content_rect_luma(const LumaPlane& luma, uint8_t threshold,
                              float dark_fraction, ContentRect& out) {
    if (!luma.valid()) return false;
    ContentRect coarse = ContentRect::full(luma.width, luma.height);
    return tighten_content_rect(coarse, luma, threshold, dark_fraction, out);
}

} // namespace wdy
