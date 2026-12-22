#define NOMINMAX
// C ABI for the C# WinUI host (windouyin_player.dll). C++ L4: real Player
// backing every export. All 28 exports are extern "C" with try/catch boundary.
#include "player.h"
#include "decode/d3d11_context.h"
#include "cache/block_store.h"
#include "demux/range_cache.h"
#include "native_stats.h"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <new>

#define WDY_EXPORT extern "C" __declspec(dllexport)

namespace {

struct WdyPlayer {
    wdy::Player player;
};

void set_error(void* h, const char* msg) {
    // Player owns its own last_error; this helper is for allocation failures.
    (void)h; (void)msg;
}

} // namespace

WDY_EXPORT void* wdy_player_create() {
    try { return new WdyPlayer(); } catch (...) { return nullptr; }
}
WDY_EXPORT void wdy_player_destroy(void* handle) {
    try { delete static_cast<WdyPlayer*>(handle); } catch (...) {}
}

// Trim the shared D3D11 device (serialized with player open/teardown inside).
WDY_EXPORT void wdy_device_trim() {
    try { wdy::D3d11Context::trim_shared(); } catch (...) {}
}

// Diagnostics: process-wide live native object counters (one compact line).
// Returns the byte count needed (excluding NUL); copies when buffer fits.
WDY_EXPORT int wdy_player_stats(char* buffer, int capacity) {
    try {
        std::string line = wdy::stats_line();
        int need = (int)line.size();
        if (buffer && capacity > need) {
            std::memcpy(buffer, line.data(), (size_t)need);
            buffer[need] = '\0';
        }
        return need;
    } catch (...) { return -1; }
}

WDY_EXPORT int wdy_player_open(void* handle, const char* path,
                               uint32_t width, uint32_t height, float scale_x, float scale_y) {
    if (!handle || !path) return -2;
    try {
        wdy::PlayerConfig cfg;
        cfg.width = width; cfg.height = height; cfg.scale_x = scale_x; cfg.scale_y = scale_y;
        auto* p = static_cast<WdyPlayer*>(handle);
        return p->player.open(path, cfg, p->player.is_paused() ? 100.0 : 100.0) ? 0 : -1;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_open_preload(void* handle, const char* path,
                                       uint32_t width, uint32_t height, float scale_x, float scale_y) {
    if (!handle || !path) return -2;
    try {
        wdy::PlayerConfig cfg;
        cfg.width = width; cfg.height = height; cfg.scale_x = scale_x; cfg.scale_y = scale_y;
        auto* p = static_cast<WdyPlayer*>(handle);
        return p->player.open_preload(path, cfg, 0.0) ? 0 : -1;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_promote(void* handle, double volume) {
    if (!handle) return -2;
    try {
        return static_cast<WdyPlayer*>(handle)->player.promote(volume) ? 0 : -1;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_can_promote(void* handle) {
    if (!handle) return 0;
    try { return static_cast<WdyPlayer*>(handle)->player.can_promote() ? 1 : 0; } catch (...) { return 0; }
}
WDY_EXPORT void wdy_player_suspend(void* handle) {
    if (!handle) return;
    try { static_cast<WdyPlayer*>(handle)->player.suspend(); } catch (...) {}
}
// Probe the last submitted frame, independently of the wall clock and frozen swap chain.
WDY_EXPORT uint64_t wdy_player_last_presented(void* handle, double* seconds) {
    if (!handle || !seconds) return 0;
    return static_cast<WdyPlayer*>(handle)->player.last_presented(*seconds);
}
WDY_EXPORT int wdy_player_resume(void* handle) {
    if (!handle) return -1;
    try { return static_cast<WdyPlayer*>(handle)->player.resume() ? 0 : -1; } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_is_suspended(void* handle) {
    if (!handle) return 0;
    try { return static_cast<WdyPlayer*>(handle)->player.is_suspended() ? 1 : 0; } catch (...) { return 0; }
}
WDY_EXPORT int wdy_player_video_width(void* handle) {
    if (!handle) return 0;
    try { return static_cast<WdyPlayer*>(handle)->player.video_width(); } catch (...) { return 0; }
}
WDY_EXPORT int wdy_player_video_height(void* handle) {
    if (!handle) return 0;
    try { return static_cast<WdyPlayer*>(handle)->player.video_height(); } catch (...) { return 0; }
}
WDY_EXPORT int wdy_player_get_content_rect(void* handle,
        uint32_t* x, uint32_t* y, uint32_t* width, uint32_t* height) {
    if (!handle || !x || !y || !width || !height) return -1;
    try { return static_cast<WdyPlayer*>(handle)->player.get_content_rect(*x,*y,*width,*height); }
    catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_get_swap_chain(void* handle, void** out) {
    if (!handle || !out) return -2;
    try { *out = static_cast<WdyPlayer*>(handle)->player.swap_chain_raw(); return *out ? 0 : -1; }
    catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_render(void* handle) {
    if (!handle) return -1;
    try { return static_cast<WdyPlayer*>(handle)->player.render_tick() ? 0 : -1; } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_resize(void* handle, uint32_t width, uint32_t height, float sx, float sy) {
    if (!handle) return -1;
    try {
        wdy::PlayerConfig cfg;
        cfg.width = width; cfg.height = height; cfg.scale_x = sx; cfg.scale_y = sy;
        static_cast<WdyPlayer*>(handle)->player.resize(cfg);
        return 0;
    } catch (...) { return -1; }
}
WDY_EXPORT void wdy_player_set_paused(void* handle, int paused) {
    if (!handle) return;
    try { static_cast<WdyPlayer*>(handle)->player.set_paused(paused != 0); } catch (...) {}
}
WDY_EXPORT void wdy_player_cancel(void* handle) {
    if (!handle) return;
    try { static_cast<WdyPlayer*>(handle)->player.cancel(); } catch (...) {}
}
WDY_EXPORT void wdy_player_toggle_pause(void* handle) {
    if (!handle) return;
    try { auto& p = static_cast<WdyPlayer*>(handle)->player; p.set_paused(!p.is_paused()); } catch (...) {}
}
WDY_EXPORT int wdy_player_seek(void* handle, double seconds) {
    if (!handle) return -1;
    try { static_cast<WdyPlayer*>(handle)->player.seek(seconds); return 0; } catch (...) { return -1; }
}
WDY_EXPORT void wdy_player_set_volume(void* handle, double volume) {
    if (!handle) return;
    try { static_cast<WdyPlayer*>(handle)->player.set_volume(volume); } catch (...) {}
}
WDY_EXPORT int wdy_player_set_super_resolution(void* handle, int mode, float scale) {
    if (!handle) return -1;
    try { static_cast<WdyPlayer*>(handle)->player.set_super_resolution((uint32_t)std::max(0,mode), scale); return 0; }
    catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_set_content_rect(void* handle, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    if (!handle) return -1;
    try {
        auto& p = static_cast<WdyPlayer*>(handle)->player;
        if (width == 0 || height == 0) p.set_content_rect(nullptr);
        else { wdy::ContentRect r{x,y,width,height}; p.set_content_rect(&r); }
        return 0;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_set_b2lite_activity(void* handle, uint32_t sw, uint32_t sh,
        const float* rows, size_t rlen, const float* cols, size_t clen) {
    if (!handle || !rows || !cols || !rlen || !clen) return -1;
    try { static_cast<WdyPlayer*>(handle)->player.set_b2lite_activity(sw, sh, rows, rlen, cols, clen); return 0; }
    catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_set_b2lite_activity_with_luma(void* handle, uint32_t sw, uint32_t sh,
        const float* rows, size_t rlen, const float* cols, size_t clen,
        const uint8_t* luma, size_t llen, uint32_t lw, uint32_t lh, size_t lstride) {
    if (!handle || !rows || !cols) return -1;
    (void)llen;
    try { static_cast<WdyPlayer*>(handle)->player.set_b2lite_activity_with_luma(
              sw, sh, rows, rlen, cols, clen, luma, lw, lh, lstride); return 0; }
    catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_set_b2lite_counts_with_luma(void* handle, uint32_t sw, uint32_t sh,
        const uint64_t* rows, size_t rlen, const uint64_t* cols, size_t clen, uint64_t frames,
        const uint8_t* luma, size_t llen, uint32_t lw, uint32_t lh, size_t lstride) {
    if (!handle || !rows || !cols || !rlen || !clen || !frames) return -1;
    try {
        static_cast<WdyPlayer*>(handle)->player.set_b2lite_counts(
            sw, sh, rows, rlen, cols, clen, frames, luma, llen, lw, lh, lstride);
        return 0;
    } catch (...) { return -1; }
}
WDY_EXPORT double wdy_player_position(void* handle) {
    if (!handle) return 0.0;
    try { return static_cast<WdyPlayer*>(handle)->player.position_seconds(); } catch (...) { return 0.0; }
}
WDY_EXPORT double wdy_player_duration(void* handle) {
    if (!handle) return 0.0;
    try { return static_cast<WdyPlayer*>(handle)->player.duration_seconds(); } catch (...) { return 0.0; }
}
WDY_EXPORT int wdy_player_is_seeking(void* handle) {
    return handle && static_cast<WdyPlayer*>(handle)->player.is_seeking() ? 1 : 0;
}
WDY_EXPORT int wdy_player_is_paused(void* handle) {
    if (!handle) return 1;
    try { return static_cast<WdyPlayer*>(handle)->player.is_paused() ? 1 : 0; } catch (...) { return 1; }
}
WDY_EXPORT int wdy_player_has_frame(void* handle) {
    if (!handle || !static_cast<WdyPlayer*>(handle)->player.has_frame()) return 0;
    try { return static_cast<WdyPlayer*>(handle)->player.has_frame() ? 1 : 0; } catch (...) { return 0; }
}
WDY_EXPORT void wdy_player_stop(void* handle) {
    if (!handle) return;
    try { static_cast<WdyPlayer*>(handle)->player.stop(); } catch (...) {}
}
WDY_EXPORT size_t wdy_player_last_error(void* handle, char* buffer, size_t len) {
    std::string text;
    try { if (handle) text = static_cast<WdyPlayer*>(handle)->player.last_error(); } catch (...) {}
    size_t needed = text.size();
    if (!buffer || len == 0) return needed;
    size_t copy = needed < len - 1 ? needed : len - 1;
    std::memcpy(buffer, text.data(), copy);
    buffer[copy] = 0;
    return needed;
}
WDY_EXPORT void wdy_player_set_high_performance(int enabled) {
    wdy::RangeReader::set_high_performance(enabled != 0);
}
WDY_EXPORT void wdy_player_cache_set_enabled(int enabled) {
    wdy::BlockStore::set_enabled(enabled != 0);
}
WDY_EXPORT int wdy_player_cache_clear() {
    try {
        auto* store = wdy::BlockStore::shared();
        if (!store) return -1;
        store->clear();
        return 0;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_cache_put(const char* vid, const char* qk, const char* oid,
        uint64_t total, uint64_t block, const uint8_t* data, size_t dlen, uint8_t prio, int pinned) {
    if (!vid || !qk || !oid || !data) return -2;
    if (!wdy::BlockStore::enabled()) return -1;
    try {
        wdy::BlockStore* store = wdy::BlockStore::shared();
        if (!store) return -4;
        wdy::CacheKey key{vid, qk, oid};
        return store->put(key, total, block, data, dlen, {prio, pinned != 0}) ? 0 : -1;
    } catch (...) { return -1; }
}
WDY_EXPORT int wdy_player_cache_has(const char* vid, const char* qk, const char* oid, uint64_t block) {
    if (!vid || !qk || !oid || !wdy::BlockStore::enabled()) return 0;
    try {
        wdy::BlockStore* store = wdy::BlockStore::shared();
        if (!store) return 0;
        return store->has(wdy::CacheKey{vid, qk, oid}, block) ? 1 : 0;
    } catch (...) { return 0; }
}
WDY_EXPORT uint64_t wdy_player_cache_used_bytes() {
    if (!wdy::BlockStore::enabled()) return 0;
    try { wdy::BlockStore* s = wdy::BlockStore::shared(); return s ? s->used_bytes() : 0; }
    catch (...) { return 0; }
}
