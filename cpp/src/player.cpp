#define NOMINMAX
// Player state machine implementation. Keep comments ASCII.
#include "player.h"
#include "native_log.h"

#include <algorithm>
#include <vector>
#include <windows.h>

namespace wdy {

struct Player::State {
    DemuxWorker demux;
    DecodeWorker decode;
    std::unique_ptr<D3d11Renderer> renderer;
    std::unique_ptr<AudioDecoder> audio_decoder;
    std::unique_ptr<AudioSink> audio_sink;
    std::shared_ptr<std::atomic<bool>> demux_cancel;
    uint64_t generation = 0;
    std::deque<DecodedFrame> held_frames;
    int video_index = -1;
    int audio_index = -1;
    uint32_t video_width = 0, video_height = 0;
    bool eof = false;
    double clock_base = 0.0;
    std::chrono::steady_clock::time_point wall_start{};
    double time_base = 0.0;
    double duration = 0.0;
    double position = 0.0;
    bool seek_clock_pending = false;
    uint64_t rendered_frames = 0;
    double max_audio_seconds = 2.0;
    bool decode_drain_sent = false;
    bool seek_in_flight = false;
    std::chrono::steady_clock::time_point seek_started{};
    bool waiting_for_keyframe = false;
    bool first_frame = false;

    double media_time() const {
        auto us = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall_start).count();
        return clock_base + us; // wall clock gate (audio underruns must not stall)
    }
    void resume_wall_clock() {
        double back = std::max(0.0, position - clock_base);
        auto back_ns = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(back));
        wall_start = std::chrono::steady_clock::time_point(
            std::chrono::steady_clock::now().time_since_epoch() - back_ns);
    }
    void do_seek(double seconds) {
        generation++;
        demux.seek(seconds, generation);
        decode.flush(generation);
        held_frames.clear();
        if (audio_decoder) audio_decoder->flush_buffers();
        if (audio_sink) audio_sink->reset_clock();
        eof = false;
        decode_drain_sent = false;
        clock_base = seconds;
        wall_start = std::chrono::steady_clock::now();
        position = seconds;
        seek_clock_pending = true;
        seek_in_flight = true;
        seek_started = std::chrono::steady_clock::now();
        waiting_for_keyframe = true;
    }
    void set_paused(bool p) { if (audio_sink) audio_sink->set_paused(p); }
    void set_volume(double v) { if (audio_sink) audio_sink->set_volume(v); }

    std::string tick(bool paused) {
        if (paused) return {};
        if (!demux.error().empty()) return "demux: " + demux.error();
        if (!decode.error().empty()) return "decode: " + decode.error();
        int packets_read = 0;
        while (!eof && packets_read < 8) {
            PacketItem item;
            if (!demux.try_pop(item)) break;
            packets_read++;
            if (item.generation() != generation) continue;
            int si = item.stream_index();
            if (si == video_index) {
                if (waiting_for_keyframe) {
                    double el = std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - seek_started).count();
                    if (!item.is_keyframe() && el < 2.0) continue;
                    waiting_for_keyframe = false;
                }
                if (!decode.try_send(item)) { demux.requeue_front(std::move(item)); break; }
            } else if (si == audio_index && audio_decoder) {
                bool full = audio_sink && audio_sink->buffered_seconds() > max_audio_seconds;
                if (!full) {
                    try {
                        auto pcm = audio_decoder->decode_packet(item.packet());
                        if (audio_sink && !pcm.empty()) audio_sink->push(pcm.data(), pcm.size());
                    } catch (...) {}
                }
            }
        }
        if (!eof && demux.is_closed_for(generation) && demux.is_empty()) {
            if (!decode_drain_sent) decode_drain_sent = decode.drain();
            if (decode_drain_sent) {
                if (audio_decoder) {
                    try {
                        auto tail = audio_decoder->flush();
                        if (audio_sink && !tail.empty()) audio_sink->push(tail.data(), tail.size());
                    } catch (...) {}
                }
                eof = true;
            }
        }
        int64_t pts = 0;
        if (!decode.front_pts(generation, pts)) return {};
        double frame_time = (double)pts * time_base;
        if (seek_clock_pending) {
            clock_base = frame_time;
            wall_start = std::chrono::steady_clock::now();
            position = frame_time;
            seek_clock_pending = false;
            seek_in_flight = false;
        }
        double mt = media_time();
        if (frame_time > mt + 0.02) return {};
        while (decode.front_pts(generation, pts)) {
            if (mt - (double)pts * time_base <= 1.0) break;
            DecodedFrame junk(nullptr, nullptr);
            decode.try_pop(generation, junk);
        }
        if (!decode.front_pts(generation, pts)) return {};
        DecodedFrame frame(nullptr, nullptr);
        if (!decode.try_pop(generation, frame)) return {};
        auto tex = frame.d3d11_texture();
        if (!tex.ptr) return "decoded frame has no D3D11 texture";
        try {
            renderer->render_no_wait(reinterpret_cast<ID3D11Texture2D*>(tex.ptr), (uint32_t)tex.slice);
        } catch (const std::exception& e) {
            // A renderer failure must not escape the tick (it used to freeze
            // playback); report it and keep ticking.
            return std::string("render: ") + e.what();
        }
        position = frame_time;
        rendered_frames++;
        first_frame = true;
        held_frames.push_back(std::move(frame));
        while (held_frames.size() > 4) held_frames.pop_front();
        return {};
    }
};

Player::Player() = default;
Player::~Player() { stop(); }

bool Player::open(const std::string& path, const PlayerConfig& config, double volume) {
    config_ = config; volume_ = volume;
    state_.reset(); pending_seek_.reset(); pending_content_rect_.reset(); last_error_.clear();
    auto open_t0 = std::chrono::steady_clock::now();
    auto ms_since = [](std::chrono::steady_clock::time_point t) {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - t).count();
    };
    try {
        Demuxer demuxer = Demuxer::open(path);
        double t_demux = ms_since(open_t0);
        const StreamInfo* v = demuxer.info().video();
        if (!v) throw std::runtime_error("no video stream");
        const StreamInfo* a = demuxer.info().audio();
        AVStream *vstream = nullptr, *astream = nullptr;
        for (unsigned i = 0; i < demuxer.context()->nb_streams; ++i) {
            AVStream* s = demuxer.context()->streams[i];
            if (!s) continue;
            if (s->index == v->index) vstream = s;
            if (a && s->index == a->index) astream = s;
        }
        if (!vstream) throw std::runtime_error("no video AVStream");

        auto t_after_demux = std::chrono::steady_clock::now();
        auto d3d11 = D3d11Context::create();
        double t_ctx = ms_since(t_after_demux);
        AVRational fps = v->frame_rate;
        DXGI_RATIONAL dxfps{ (UINT)std::max(1, fps.num), (UINT)std::max(1, fps.den) };
        auto renderer = D3d11Renderer::create_for_composition(*d3d11, config.width, config.height,
                                                               v->width, v->height, dxfps);
        renderer.set_matrix_transform(config.scale_x, config.scale_y);
        double t_renderer = ms_since(t_after_demux);
        // Decoder on a CLONE sharing the same device + gate.
        auto t_before_decoder = std::chrono::steady_clock::now();
        auto video_decoder = D3d11vaDecoder::create(vstream, d3d11->clone());
        double t_decoder = ms_since(t_before_decoder);

        auto state = std::make_unique<State>();
        state->renderer = std::make_unique<D3d11Renderer>(std::move(renderer));
        state->video_index = v->index;
        state->audio_index = a ? a->index : -1;
        state->video_width = v->width; state->video_height = v->height;
        state->time_base = av_ratio(v->time_base);
        state->duration = v->duration_seconds;
        state->max_audio_seconds = std::max(0.1, config.max_audio_seconds);
        state->wall_start = std::chrono::steady_clock::now();

        // Audio: decoder + sink (sink failure -> silent playback, matches rust).
        if (astream) {
            try { state->audio_decoder = std::make_unique<AudioDecoder>(AudioDecoder::create(astream)); }
            catch (...) { state->audio_decoder.reset(); }
        }
        if (state->audio_decoder) {
            try { state->audio_sink = AudioSink::create(48000, 2); state->audio_sink->set_volume(volume); }
            catch (...) { state->audio_sink.reset(); }
        }
        auto t_before_threads = std::chrono::steady_clock::now();
        state->demux = DemuxWorker::spawn(std::move(demuxer), config.max_packet_bytes, 32*1024*1024);
        state->demux_cancel = state->demux.cancel_handle();
        state->decode = DecodeWorker::spawn(std::move(video_decoder), std::max((size_t)1, config.max_video_frames));
        state_.reset();
        state_ = std::move(state);
        apply_pending_content_rect();
        apply_super_resolution();
        state_->set_paused(paused_);
        native_log("open %.80s: demux=%.0fms ctx=%.0fms renderer=%.0fms decoder=%.0fms "
                   "threads=%.0fms total=%.0fms",
                   path.c_str(), t_demux, t_ctx, t_renderer, t_decoder,
                   ms_since(t_before_threads), ms_since(open_t0));
        return true;
    } catch (const std::exception& e) { last_error_ = e.what(); return false; }
}

void Player::render_tick() {
    struct TickGuard {
        Player* self;
        std::chrono::steady_clock::time_point t0;
        ~TickGuard() {
            self->record_tick_ms(std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - t0).count());
        }
    } tick_guard{this, std::chrono::steady_clock::now()};
    if (!state_) return;
    if (pending_seek_) {
        double el = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - pending_seek_at_).count();
        bool settled = !state_->seek_in_flight || el > 2.0;
        if (settled && el > 0.15) {
            double target = *pending_seek_;
            pending_seek_.reset();
            state_->do_seek(target);
            if (paused_) { // force a frame after a paused seek
                auto before = state_->rendered_frames;
                for (int i = 0; i < 8 && state_->rendered_frames == before; ++i) {
                    state_->tick(false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }
    }
    auto err = state_->tick(paused_);
    if (!err.empty()) last_error_ = err;
}

void Player::record_tick_ms(double ms) {
    tick_count_++;
    tick_total_ms_ += ms;
    if (ms > tick_max_ms_) tick_max_ms_ = ms;
    if (ms > 8.0) tick_slow_++;
    if (tick_count_ % 120 == 0) {
        native_log("tick stats: n=%llu avg=%.2fms max=%.1fms slow(>8ms)=%d",
                   (unsigned long long)tick_count_, tick_total_ms_ / 120.0,
                   tick_max_ms_, tick_slow_);
        tick_total_ms_ = 0.0;
        tick_max_ms_ = 0.0;
        tick_slow_ = 0;
    }
}

void Player::resize(const PlayerConfig& c) {
    config_ = c;
    if (state_) { state_->renderer->resize(c.width, c.height); state_->renderer->set_matrix_transform(c.scale_x, c.scale_y); }
    apply_pending_content_rect();
}
void Player::seek(double seconds) {
    if (!state_) return;
    pending_seek_ = seconds;
    pending_seek_at_ = paused_ ? std::chrono::steady_clock::now() - std::chrono::seconds(1)
                               : std::chrono::steady_clock::now();
    state_->position = seconds;
    last_error_.clear();
}
void Player::set_paused(bool p) {
    paused_ = p;
    if (state_) { state_->set_paused(p); if (p) state_->position = state_->media_time(); else state_->resume_wall_clock(); }
}
void Player::set_volume(double v) { volume_ = v; if (state_) state_->set_volume(v); }
void Player::stop() { state_.reset(); paused_ = false; last_error_.clear(); pending_seek_.reset(); pending_content_rect_.reset(); }

int Player::video_width() const { return state_ ? (int)state_->video_width : 0; }
int Player::video_height() const { return state_ ? (int)state_->video_height : 0; }
double Player::position_seconds() const {
    if (!state_) return 0.0;
    if (paused_ || state_->eof) return state_->position;
    return std::max(0.0, state_->media_time());
}
double Player::duration_seconds() const { return state_ ? state_->duration : 0.0; }
bool Player::has_frame() const { return state_ && state_->first_frame; }
int Player::get_content_rect(uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const {
    if (!state_ || !pending_content_rect_) return 1;
    x = pending_content_rect_->x; y = pending_content_rect_->y;
    w = pending_content_rect_->width; h = pending_content_rect_->height;
    return 0;
}
void* Player::swap_chain_raw() const {
    if (!state_) return nullptr;
    IUnknown* unk = nullptr;
    if (FAILED(state_->renderer->swap_chain()->QueryInterface(IID_PPV_ARGS(&unk)))) return nullptr;
    return unk; // AddRef'd; caller releases via Release
}
void Player::set_content_rect(const ContentRect* rect) {
    if (rect) pending_content_rect_ = *rect; else pending_content_rect_.reset();
    apply_pending_content_rect();
}
void Player::set_super_resolution(uint32_t mode, float scale) { sr_mode_ = mode; sr_scale_ = scale; apply_super_resolution(); }
void Player::apply_b2lite(uint32_t sw, uint32_t sh, const B2LiteAccumulator& acc,
                          const uint8_t* luma, uint32_t lw, uint32_t lh, size_t lstride) {
    ContentRect coarse{};
    if (!acc.content_rect(coarse)) { set_content_rect(nullptr); return; }
    ContentRect tightened = coarse;
    if (luma && lw && lh) {
        LumaPlane plane{luma, lw, lh, lstride};
        ContentRect luma_rect{};
        if (detect_content_rect_luma_max(plane, 24, luma_rect)) {
            ContentRect scaled{};
            if (luma_rect.scale_to(lw, lh, sw, sh, scaled))
                tightened = coarse.union_with(scaled); // union only: never shrink
        }
    }
    // Map shadow resolution -> current video resolution when they differ.
    uint32_t tw = (uint32_t)std::max(0, video_width());
    uint32_t th = (uint32_t)std::max(0, video_height());
    ContentRect final_rect = tightened;
    if (tw && th && (tw != sw || th != sh)) {
        ContentRect mapped{};
        if (tightened.scale_to(sw, sh, tw, th, mapped)) final_rect = mapped;
    }
    set_content_rect(&final_rect);
}

void Player::set_b2lite_activity(uint32_t sw, uint32_t sh, const float* rows, size_t rlen,
                                 const float* cols, size_t clen) {
    try {
        auto cfg = B2LiteConfig::make(sw, sh); cfg.min_frames = 1;
        std::vector<float> r(rows, rows + rlen), c(cols, cols + clen);
        auto acc = B2LiteAccumulator::from_activity(cfg, r, c);
        apply_b2lite(sw, sh, acc, nullptr, 0, 0, 0);
    } catch (const std::exception& e) { last_error_ = e.what(); }
}

void Player::set_b2lite_activity_with_luma(uint32_t sw, uint32_t sh, const float* rows, size_t rlen,
                                           const float* cols, size_t clen,
                                           const uint8_t* luma, uint32_t lw, uint32_t lh, size_t lstride) {
    try {
        auto cfg = B2LiteConfig::make(sw, sh); cfg.min_frames = 1;
        std::vector<float> r(rows, rows + rlen), c(cols, cols + clen);
        auto acc = B2LiteAccumulator::from_activity(cfg, r, c);
        apply_b2lite(sw, sh, acc, luma, lw, lh, lstride);
    } catch (const std::exception& e) { last_error_ = e.what(); }
}

void Player::set_b2lite_counts(uint32_t sw, uint32_t sh, const uint64_t* rows, size_t rlen,
                               const uint64_t* cols, size_t clen, uint64_t frames,
                               const uint8_t* luma, size_t, uint32_t lw, uint32_t lh, size_t lstride) {
    try {
        auto cfg = B2LiteConfig::make(sw, sh); cfg.min_frames = 3;
        std::vector<uint64_t> r(rows, rows + rlen), c(cols, cols + clen);
        auto acc = B2LiteAccumulator::from_counts(cfg, r, c, frames);
        apply_b2lite(sw, sh, acc, luma, lw, lh, lstride);
    } catch (const std::exception& e) { last_error_ = e.what(); }
}
void Player::cancel() { if (state_) state_->demux_cancel->store(true); }
void Player::apply_pending_content_rect() {
    if (!state_) return;
    if (pending_content_rect_) {
        auto r = *pending_content_rect_;
        state_->renderer->set_source_rect((int)r.x, (int)r.y, (int)r.width, (int)r.height);
    } else state_->renderer->set_source_rect(0, 0, 0, 0);
}
void Player::apply_super_resolution() { if (state_) state_->renderer->set_super_resolution(sr_mode_, sr_scale_); }

} // namespace wdy
