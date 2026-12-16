// Player facade (C++ port of rust player.rs) + C ABI backing state.
// Owns demux/decode/audio/render; host drives render_tick + UI commands.
#pragma once

#include "decode/decode_worker.h"
#include "demux/packet_queue.h"
#include "audio/audio_decoder.h"
#include "audio/audio_sink.h"
#include "render/d3d11_renderer.h"
#include "blackbar/blackbar.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace wdy {

struct PlayerConfig {
    uint32_t width = 1280, height = 720;
    float scale_x = 1.0f, scale_y = 1.0f;
    size_t max_video_frames = 8;
    double max_audio_seconds = 2.0;
    size_t max_packet_bytes = 8 * 1024 * 1024;
};

class Player {
public:
    Player();
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // Open with physical output size; builds composition swapchain + pipeline.
    bool open(const std::string& path, const PlayerConfig& config, double volume);

    // One composition tick: pump packets, decode, present when due.
    void render_tick();
    // Diagnostics: accumulates render-tick cost, logs a summary every 120 ticks.
    void record_tick_ms(double ms);

    void resize(const PlayerConfig& config);
    void seek(double seconds);
    void set_paused(bool paused);
    void set_volume(double volume);
    void stop();

    // getters (C ABI surface)
    int video_width() const;
    int video_height() const;
    double position_seconds() const;
    double duration_seconds() const;
    bool is_paused() const { return paused_; }
    bool has_frame() const;
    int get_content_rect(uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const;
    void* swap_chain_raw() const;             // AddRef'd IUnknown*
    void set_content_rect(const ContentRect* rect);
    void set_super_resolution(uint32_t mode, float scale);
    void set_b2lite_activity(uint32_t sw, uint32_t sh, const float* rows, size_t rlen,
                             const float* cols, size_t clen);
    void set_b2lite_activity_with_luma(uint32_t sw, uint32_t sh, const float* rows, size_t rlen,
                                       const float* cols, size_t clen,
                                       const uint8_t* luma, uint32_t lw, uint32_t lh, size_t lstride);
    void set_b2lite_counts(uint32_t sw, uint32_t sh, const uint64_t* rows, size_t rlen,
                           const uint64_t* cols, size_t clen, uint64_t frames,
                           const uint8_t* luma, size_t llen, uint32_t lw, uint32_t lh, size_t lstride);
    void cancel();
    std::string last_error() const { return last_error_; }

private:
    struct State;
    std::unique_ptr<State> state_;
    PlayerConfig config_;
    bool paused_ = false;
    double volume_ = 100.0;
    // Render-tick cost sampling (diagnostics only): every 120 ticks a summary
    // line goes to native.log so perceived jank can be traced to tick spikes.
    uint64_t tick_count_ = 0;
    double tick_total_ms_ = 0.0;
    double tick_max_ms_ = 0.0;
    int tick_slow_ = 0;
    std::string last_error_;
    std::optional<double> pending_seek_;
    std::chrono::steady_clock::time_point pending_seek_at_{};
    std::optional<ContentRect> pending_content_rect_;
    uint32_t sr_mode_ = 0;
    float sr_scale_ = 0.0f;

    void apply_pending_content_rect();
    void apply_b2lite(uint32_t sw, uint32_t sh, const B2LiteAccumulator& acc,
                      const uint8_t* luma, uint32_t lw, uint32_t lh, size_t lstride);
    void apply_super_resolution();
};

} // namespace wdy
