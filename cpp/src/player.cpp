#define NOMINMAX
// Player state machine implementation. Keep comments ASCII.
#include "player.h"
#include "demux/range_cache.h"
#include "native_log.h"
#include "native_stats.h"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>
#include <psapi.h>

namespace wdy {

namespace {

constexpr int kPreloadMiniPoolSurfaces = 6;
constexpr size_t kPreloadSpoolCapBytes = 8 * 1024 * 1024;
constexpr ULONGLONG kPreloadFirstFrameTimeoutMs = 5000;

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

long long current_private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return static_cast<long long>(pmc.PrivateUsage);
    return 0;
}

// Rough size of a full D3D11VA surface pool for this stream (NV12 1.5 B/px).
// Measured pool surfaces: 1080p 28 (extra 8 + 20), 4K 32 (extra 16 + 16).
// Used only to decide whether to wait for the outgoing page's pool release.
long long estimate_full_pool_bytes(uint32_t width, uint32_t height) {
    uint32_t long_side = std::max(width, height);
    int extra = long_side >= 3000 ? 16 : (long_side >= 1900 ? 12 : 8);
    int surfaces = extra + (long_side >= 3000 ? 16 : 20);
    return static_cast<long long>(width) * height * 3 / 2 * surfaces;
}

// The outgoing page releases its full decoder asynchronously on its own
// worker thread. Wait briefly for that release so a new full pool is not
// allocated on top of the old one (keeps the switch peak under the hard cap).
void wait_for_promote_headroom(uint32_t width, uint32_t height) {
    const char* env = std::getenv("WDY_PROMOTE_GATE_MB");
    long long limit_mb = 960;
    if (env) {
        long long v = std::atoll(env);
        if (v <= 0) return;       // WDY_PROMOTE_GATE_MB=0 disables the wait
        if (v > 0) limit_mb = v;
    }
    const long long limit = limit_mb * 1024 * 1024;
    const long long reserve = estimate_full_pool_bytes(width, height);
    ULONGLONG start = GetTickCount64();
    while (current_private_bytes() + reserve > limit && GetTickCount64() - start < 250) {
        Sleep(5);
    }
}

} // namespace

struct Player::State {
    DemuxWorker demux;
    DecodeWorker decode;
    std::unique_ptr<D3d11Renderer> renderer;
    std::unique_ptr<AudioDecoder> audio_decoder;
    std::unique_ptr<AudioSink> audio_sink;
    std::shared_ptr<std::atomic<bool>> demux_cancel;
    uint64_t generation = 0;
    uint64_t packet_generation = 0;
    std::deque<DecodedFrame> held_frames;
    std::optional<DecodedFrame> retry_frame;
    Clock::time_point present_blocked{};
    int video_index = -1;
    int audio_index = -1;
    uint32_t video_width = 0, video_height = 0;
    bool eof = false;
    double clock_base = 0.0;
    std::chrono::steady_clock::time_point wall_start{};
    double time_base = 0.0;
    double duration = 0.0;
    double position = 0.0;
    uint64_t rendered_frames = 0;
    double presented_pts = 0.0;
    double max_audio_seconds = 2.0;
    bool decode_drain_sent = false;
    bool seek_in_flight = false;
    unsigned retries = 0;
    Clock::time_point waiting_since{};
    bool failed = false;
    std::chrono::steady_clock::time_point seek_started{};
    bool waiting_for_keyframe = false;
    double audio_drop_to = -1.0;
    double last_audio_pts = -1.0;
    double audio_time_base = 0.0;
    bool first_frame = false;
    Clock::time_point first_frame_start{};
    const char* pending_frame = nullptr;
    bool suspended = false;
    // 保险票据：suspend 时扣下已经打开的 Demuxer（AVFormatContext + range 会话），
    // resume 时直接 seek 回原地续播，不必重走网络 open/find_stream_info。
    std::shared_ptr<Demuxer> parked_demux;
    double parked_pos = 0.0;

    State() { bump_counter(stats().sources, stats().sources_peak, 1); }
    ~State() { bump_counter(stats().sources, stats().sources_peak, -1); }
    State(const State&) = delete;
    State& operator=(const State&) = delete;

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
    // A seek lands on a keyframe. Decode its dependencies, but only queue
    // video and audio at the requested time. A parked demuxer already sought.
    void begin_seek(double seconds, bool advance = false) {
        const int64_t minimum_pts = time_base > 0.0
            ? static_cast<int64_t>((seconds - 0.02) / time_base) : INT64_MIN;
        if (advance) decode.discard_before(minimum_pts);
        else decode.flush(generation, minimum_pts);
        last_audio_pts = -1.0;
        audio_drop_to = audio_time_base > 0.0 ? seconds : -1.0;
        held_frames.clear();
        retry_frame.reset();
        present_blocked = {};
        if (audio_decoder) audio_decoder->flush_buffers();
        if (audio_sink) {
            audio_sink->set_paused(true);
            audio_sink->reset_clock();
        }
        eof = false;
        decode_drain_sent = false;
        clock_base = seconds;
        wall_start = std::chrono::steady_clock::now();
        position = seconds;
        seek_in_flight = true;
        seek_started = Clock::now();
        waiting_since = seek_started;
        failed = false;
        waiting_for_keyframe = !advance;
    }
    void do_seek(double seconds, bool reconnect = false) {
        // A buffered seek starts a new decoder generation while the demux
        // worker keeps appending to the same contiguous packet stream.
        if (!reconnect && !failed && RangeReader::high_performance() && time_base > 0) {
            // Never run through a drained decoder or discard audio already
            // consumed past the target. Near EOF retain the final-frame fallback.
            bool advance = !seek_in_flight && !eof && first_frame &&
                seconds > position + 0.5 && seconds < duration - 0.25 &&
                (!audio_decoder || (last_audio_pts >= 0 && seconds > last_audio_pts + 0.05));
            auto mode = demux.seek_buffered(packet_generation, video_index,
                (int64_t)(seconds / time_base), advance ? (int64_t)(position / time_base) : AV_NOPTS_VALUE);
            if (mode != BufferedSeek::Miss) {
                if (mode == BufferedSeek::Replay) ++generation;
                begin_seek(seconds, mode == BufferedSeek::Advance);
                return;
            }
        }
        ++generation;
        packet_generation = generation;
        demux.seek(seconds, packet_generation, reconnect);
        begin_seek(seconds);
        // Give the demux worker up to 2 ms to feed this tick instead of waiting
        // a full Windows timer interval to start decoding.
        demux.wait_for_preroll();
    }
    void set_paused(bool p) { if (audio_sink) audio_sink->set_paused(p || seek_in_flight); }
    void set_volume(double v) { if (audio_sink) audio_sink->set_volume(v); }

    void pump_packets(bool before_audio) {
        int packets_read = 0;
        const bool fast_seek = seek_in_flight && RangeReader::high_performance();
        const int packet_limit = fast_seek ? 192 : (seek_in_flight ? 64 : 8);
        while (!eof && packets_read < packet_limit) {
            PacketItem item;
            if (!demux.try_pop(item, RangeReader::high_performance())) break;
            packets_read++;
            if (item.generation() != packet_generation) continue;
            int si = item.stream_index();
            if (si == video_index) {
                if (waiting_for_keyframe) {
                    double el = std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - seek_started).count();
                    if (!item.is_keyframe() && el < 2.0) continue;
                    waiting_for_keyframe = false;
                }
                // Keep exact decoding near the target, including the final frame
                // used when seeking all the way to the end.
                const bool discard_nonref = fast_seek && position < duration - 0.25 &&
                    time_base > 0 && item.pts() != AV_NOPTS_VALUE && item.pts() * time_base < position - 0.25;
                // Deep queuing helps decode dependencies, but pumping another
                // second of audio past the target prevents a following short seek.
                bool preroll = seek_in_flight && (!fast_seek || item.pts() == AV_NOPTS_VALUE ||
                    item.pts() * time_base <= position);
                if (!decode.try_send(item, preroll, discard_nonref, generation)) {
                    demux.requeue_front(std::move(item));
                    break;
                }
            } else if (si == audio_index && audio_decoder) {
                if (audio_drop_to >= 0.0) {
                    if (item.pts() != INT64_MIN && item.pts() * audio_time_base + 0.02 < audio_drop_to)
                        continue;
                    audio_drop_to = -1.0;
                }
                if (before_audio) {
                    demux.requeue_front(std::move(item));
                    break;
                }
                last_audio_pts = item.pts() == AV_NOPTS_VALUE ? -1.0 : item.pts() * audio_time_base;
                bool full = audio_sink && audio_sink->buffered_seconds() > max_audio_seconds;
                if (!full) {
                    try {
                        auto pcm = audio_decoder->decode_packet(item.packet());
                        if (audio_sink && !pcm.empty()) audio_sink->push(pcm.data(), pcm.size());
                    } catch (...) {}
                }
            }
        }
    }

    std::string tick(bool paused) {
        if (paused && !seek_in_flight) return {};
        if (auto error = demux.error(); !error.empty()) return "demux: " + error;
        if (!decode.error().empty()) return "decode: " + decode.error();
        if (retry_frame) {
            auto frame = std::move(*retry_frame);
            retry_frame.reset();
            return present(std::move(frame), paused);
        }
        pump_packets(false);
        if (!eof && demux.is_closed_for(packet_generation) && demux.is_empty()) {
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
        if (!decode.front_pts(generation, pts)) {
            if (eof && decode.drained(generation)) {
                if (seek_in_flight) return "seek: no decodable frame at target";
                if (duration > position + 1.0) return "demux: premature end of stream";
                return {};
            }
            if (waiting_since == Clock::time_point{}) waiting_since = Clock::now();
            if (Clock::now() - waiting_since > std::chrono::seconds(5))
                return "demux: timed out waiting for video";
            return {};
        }
        if (!seek_in_flight) {
            // Rebase after an underrun. Dropping everything behind the wall
            // clock can starve presentation indefinitely on a slow connection.
            if (waiting_since != Clock::time_point{} &&
                Clock::now() - waiting_since > std::chrono::milliseconds(150)) {
                clock_base = position;
                wall_start = Clock::now();
            }
            waiting_since = {};
            double mt = media_time();
            if (pts * time_base > mt + 0.02) return {};
            while (mt - pts * time_base > 1.0) {
                DecodedFrame junk(nullptr, nullptr);
                decode.try_pop(generation, junk);
                if (!decode.front_pts(generation, pts)) {
                    clock_base = position;
                    wall_start = Clock::now();
                    return {};
                }
            }
        }
        DecodedFrame frame(nullptr, nullptr);
        if (!decode.try_pop(generation, frame)) return {};
        return present(std::move(frame), paused);
    }

    std::string present(DecodedFrame frame, bool paused) {
        auto tex = frame.d3d11_texture();
        if (!tex.ptr) return "decoded frame has no D3D11 texture";
        auto render_start = pending_frame ? Clock::now() : Clock::time_point{};
        try {
            if (!renderer->render_no_wait(reinterpret_cast<ID3D11Texture2D*>(tex.ptr), (uint32_t)tex.slice)) {
                if (present_blocked == Clock::time_point{}) present_blocked = Clock::now();
                if (Clock::now() - present_blocked > std::chrono::seconds(2))
                    return "render: swap chain did not accept video";
                // A busy swap chain may reject the only frame of a paused
                // seek or the final frame. Keep that surface until submitted.
                if (seek_in_flight || eof) retry_frame.emplace(std::move(frame));
                return {};
            }
            present_blocked = {};
        } catch (const std::exception& e) {
            return std::string("render: ") + e.what();
        }
        if (frame.pts() != INT64_MIN) position = frame.pts() * time_base;
        if (seek_in_flight) {
            clock_base = position;
            wall_start = Clock::now();
            seek_in_flight = false;
            set_paused(paused);
        }
        waiting_since = {};
        if (position >= clock_base + 2.0) retries = 0;
        presented_pts = position;
        rendered_frames++;
        first_frame = true;
        if (pending_frame) {
            native_log("first-frame %s: render_submit=%.2fms total=%.2fms pts=%.3fs",
                       pending_frame, ms_since(render_start), ms_since(first_frame_start), presented_pts);
            pending_frame = nullptr;
        }
        held_frames.push_back(std::move(frame));
        while (held_frames.size() > 4) held_frames.pop_front();
        return {};
    }
};

Player::Player() { bump_counter(stats().players, stats().players_peak, 1); }
Player::~Player() { stop(); bump_counter(stats().players, stats().players_peak, -1); }

bool Player::open(const std::string& path, const PlayerConfig& config, double volume) {
    config_ = config; volume_ = volume;
    {
        std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
        state_.reset(); preload_.reset(); d3d11_.reset();
    }
    suspended_ = false;
    cancel_flag_.store(false);
    path_ = path;
    {
        std::lock_guard<std::mutex> lock(cancel_mu_);
        state_cancel_.reset();
        preload_cancel_.reset();
    }
    pending_seek_.reset(); pending_content_rect_.reset(); last_error_.clear();
    auto open_t0 = std::chrono::steady_clock::now();
    try {
        native_log("open stage=demux %.80s", path.c_str());
        auto demuxer = std::make_shared<Demuxer>(Demuxer::open(path));
        double t_demux = ms_since(open_t0);
        native_log("open stage=demux-ok %.0fms %.80s", t_demux, path.c_str());
        const StreamInfo* v = demuxer->info().video();
        if (!v) throw std::runtime_error("no video stream");
        const StreamInfo* a = demuxer->info().audio();
        AVStream *vstream = nullptr, *astream = nullptr;
        for (unsigned i = 0; i < demuxer->context()->nb_streams; ++i) {
            AVStream* s = demuxer->context()->streams[i];
            if (!s) continue;
            if (s->index == v->index) vstream = s;
            if (a && s->index == a->index) astream = s;
        }
        if (!vstream) throw std::runtime_error("no video AVStream");

        auto t_after_demux = std::chrono::steady_clock::now();
        native_log("open stage=device %.80s", path.c_str());
        std::unique_lock<std::mutex> d3d_life(D3d11Context::lifecycle_mutex());
        d3d11_ = D3d11Context::create();
        double t_ctx = ms_since(t_after_demux);
        native_log("open stage=device-ok %.0fms %.80s", t_ctx, path.c_str());
        AVRational fps = v->frame_rate;
        DXGI_RATIONAL dxfps{ (UINT)std::max(1, fps.num), (UINT)std::max(1, fps.den) };
        auto renderer = D3d11Renderer::create_for_composition(*d3d11_, config.width, config.height,
                                                               v->width, v->height, dxfps);
        renderer.set_matrix_transform(config.scale_x, config.scale_y);
        double t_renderer = ms_since(t_after_demux) - t_ctx;
        native_log("open stage=renderer-ok %.0fms %.80s", t_renderer, path.c_str());
        // Decoder on a CLONE sharing the same device + gate.
        auto t_before_decoder = std::chrono::steady_clock::now();
        auto video_decoder = D3d11vaDecoder::create(vstream, d3d11_->clone());
        double t_decoder = ms_since(t_before_decoder);
        native_log("open stage=decoder-ok %.0fms %.80s", t_decoder, path.c_str());
        d3d_life.unlock();

        auto state = std::make_unique<State>();
        state->first_frame_start = open_t0;
        state->pending_frame = "cold";
        state->renderer = std::make_unique<D3d11Renderer>(std::move(renderer));
        state->video_index = v->index;
        state->audio_index = a ? a->index : -1;
        state->video_width = v->width; state->video_height = v->height;
        state->time_base = av_ratio(v->time_base);
        state->audio_time_base = a ? av_ratio(a->time_base) : 0.0;
        state->duration = v->duration_seconds;
        state->max_audio_seconds = std::max(0.1, config.max_audio_seconds);
        state->wall_start = std::chrono::steady_clock::now();

        auto audio_start = Clock::now();
        // Audio: decoder + sink (sink failure -> silent playback, matches rust).
        if (astream && !std::getenv("WDY_DIAG_NO_AUDIO")) {
            try { state->audio_decoder = std::make_unique<AudioDecoder>(AudioDecoder::create(astream)); }
            catch (...) { state->audio_decoder.reset(); }
        }
        if (state->audio_decoder) {
            try { state->audio_sink = AudioSink::create(48000, 2); state->audio_sink->set_volume(volume); }
            catch (...) { state->audio_sink.reset(); }
        }
        double audio_ms = ms_since(audio_start);
        auto t_before_threads = std::chrono::steady_clock::now();
        state->demux = DemuxWorker::spawn(demuxer, config.max_packet_bytes, 32*1024*1024);
        state->demux_cancel = state->demux.cancel_handle();
        state->decode = DecodeWorker::spawn(std::move(video_decoder), std::max((size_t)1, config.max_video_frames));
        {
            std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
            state_.reset();
            state_ = std::move(state);
        }
        {
            std::lock_guard<std::mutex> lock(cancel_mu_);
            state_cancel_ = state_->demux_cancel;
        }
        apply_pending_content_rect();
        apply_super_resolution();
        state_->set_paused(paused_);
        stats().sources_created.fetch_add(1);
        double network_ms = demuxer->info().network_open_ms;
        native_log("open: network_open=%.1fms demux=%.0fms ctx=%.0fms renderer=%.0fms decoder=%.0fms "
                   "audio=%.0fms threads=%.0fms total=%.0fms",
                   network_ms, t_demux - network_ms, t_ctx, t_renderer, t_decoder, audio_ms,
                   ms_since(t_before_threads), ms_since(open_t0));
        return true;
    } catch (const std::exception& e) {
        last_error_ = e.what();
        std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
        d3d11_.reset();
        return false;
    }
}

struct Player::PreloadState {
    std::string path;
    std::shared_ptr<Demuxer> demuxer;
    std::unique_ptr<D3d11Renderer> renderer;
    std::optional<D3d11vaDecoder> decoder;
    std::vector<PacketItem> spool;
    size_t spool_bytes = 0;
    bool handoff_ready = true;
    bool has_frame = false;
    int video_index = -1;
    int audio_index = -1;
    uint32_t video_width = 0, video_height = 0;
    double time_base = 0.0;
    double duration = 0.0;
    double first_pts_seconds = 0.0;
    PlayerConfig config;
    double volume = 100.0;
};

bool Player::open_preload(const std::string& path, const PlayerConfig& config, double volume) {
    config_ = config; volume_ = volume;
    {
        std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
        state_.reset(); preload_.reset(); d3d11_.reset();
    }
    suspended_ = false;
    cancel_flag_.store(false);
    path_ = path;
    {
        std::lock_guard<std::mutex> lock(cancel_mu_);
        state_cancel_.reset();
        preload_cancel_.reset();
    }
    pending_seek_.reset(); pending_content_rect_.reset(); last_error_.clear();
    paused_ = true;
    auto start = Clock::now();
    try {
        auto demuxer = std::make_shared<Demuxer>(Demuxer::open(path));
        double network_ms = demuxer->info().network_open_ms;
        double demux_ms = ms_since(start) - network_ms;
        const StreamInfo* v = demuxer->info().video();
        if (!v) throw std::runtime_error("no video stream");
        const StreamInfo* a = demuxer->info().audio();
        AVStream* vstream = nullptr;
        for (unsigned i = 0; i < demuxer->context()->nb_streams; ++i) {
            AVStream* s = demuxer->context()->streams[i];
            if (!s) continue;
            if (s->index == v->index) vstream = s;
        }
        if (!vstream) throw std::runtime_error("no video AVStream");

        std::unique_lock<std::mutex> d3d_life(D3d11Context::lifecycle_mutex());
        d3d11_ = D3d11Context::create();
        AVRational fps = v->frame_rate;
        DXGI_RATIONAL dxfps{ (UINT)std::max(1, fps.num), (UINT)std::max(1, fps.den) };
        auto renderer = D3d11Renderer::create_for_composition(*d3d11_, config.width, config.height,
                                                               v->width, v->height, dxfps);
        renderer.set_matrix_transform(config.scale_x, config.scale_y);

        auto pre = std::make_unique<PreloadState>();
        pre->path = path;
        pre->demuxer = std::move(demuxer);
        pre->renderer = std::make_unique<D3d11Renderer>(std::move(renderer));
        pre->video_index = v->index;
        pre->audio_index = a ? a->index : -1;
        pre->video_width = v->width;
        pre->video_height = v->height;
        pre->time_base = av_ratio(v->time_base);
        pre->duration = v->duration_seconds;
        pre->config = config;
        pre->volume = volume;
        pre->decoder.emplace(D3d11vaDecoder::create(vstream, d3d11_->clone(), kPreloadMiniPoolSurfaces));
        d3d_life.unlock();

        const Ffmpeg& ff = Ffmpeg::ensure_loaded();
        const FfmpegApi& api = ff.api();
        AVPacket* pkt = api.av_packet_alloc();
        if (!pkt) throw std::runtime_error("av_packet_alloc returned null");
        auto decode_start = Clock::now();
        double read_decode_ms = 0.0;
        double render_ms = 0.0;
        bool waiting_keyframe = true;
        ULONGLONG deadline = GetTickCount64() + kPreloadFirstFrameTimeoutMs;
        try {
            while (!pre->has_frame) {
                if (cancel_flag_.load() || GetTickCount64() > deadline) break;
                PacketRead r;
                try { r = pre->demuxer->read_packet(pkt); }
                catch (const std::exception&) { break; }
                if (r == PacketRead::Eof) break;
                if (r == PacketRead::Again) { Sleep(1); continue; }
                int si = pkt->stream_index;
                if (si != pre->video_index && si != pre->audio_index) {
                    api.av_packet_unref(pkt);
                    continue;
                }
                if (pre->handoff_ready) {
                    size_t sz = pkt->size > 0 ? (size_t)pkt->size : 0;
                    if (pre->spool_bytes + sz > kPreloadSpoolCapBytes) {
                        pre->handoff_ready = false;
                        pre->spool.clear();
                        pre->spool_bytes = 0;
                    } else {
                        AVPacket* copy = api.av_packet_clone(pkt);
                        if (copy) {
                            pre->spool.emplace_back(copy, 0, &ff);
                            pre->spool_bytes += sz;
                        } else {
                            pre->handoff_ready = false;
                        }
                    }
                }
                if (si == pre->video_index) {
                    if (waiting_keyframe) {
                        if ((pkt->flags & 0x0001) == 0) {
                            api.av_packet_unref(pkt);
                            continue;
                        }
                        waiting_keyframe = false;
                    }
                    try { pre->decoder->send_packet(pkt); }
                    catch (const std::exception&) {
                        try { pre->decoder->flush_buffers(); } catch (...) {}
                    }
                    api.av_packet_unref(pkt);
                    for (;;) {
                        try {
                            DecodedFrame frame = pre->decoder->receive_frame();
                            auto tex = frame.d3d11_texture();
                            if (tex.ptr) {
                                auto render_start = Clock::now();
                                read_decode_ms = ms_since(decode_start);
                                if (!pre->renderer->render(reinterpret_cast<ID3D11Texture2D*>(tex.ptr),
                                                           (uint32_t)tex.slice)) continue;
                                render_ms = ms_since(render_start);
                                pre->first_pts_seconds = (double)frame.pts() * pre->time_base;
                                pre->has_frame = true;
                            }
                            if (pre->has_frame) break;
                        } catch (const D3d11vaDecoder::FrameUnavailable&) { break; }
                    }
                } else {
                    api.av_packet_unref(pkt);
                }
            }
        } catch (...) {
            api.av_packet_free(&pkt);
            throw;
        }
        api.av_packet_free(&pkt);
        if (!pre->has_frame) {
            last_error_ = "preload: no first frame decoded";
            return false;
        }
        // First frame is already presented into the swapchain; the mini
        // decoder and its 6-surface pool are no longer needed. Drop cached
        // input views first (they pin decoded slices), then the decoder.
        {
            std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
            pre->renderer->release_input_views();
            pre->decoder.reset();
            pre->renderer->trim_device_memory();
        }
        double spool_mb = (double)pre->spool_bytes / (1024.0 * 1024.0);
        bool handoff = pre->handoff_ready;
        double first = pre->first_pts_seconds;
        preload_ = std::move(pre);
        {
            std::lock_guard<std::mutex> lock(cancel_mu_);
            preload_cancel_ = preload_->demuxer->cancel_handle();
        }
        native_log("preload: mini=%d spool=%.1fMB handoff=%d first=%.2fs "
                   "network_open=%.1fms demux=%.1fms read_decode=%.2fms render_submit=%.2fms total=%.2fms",
                   kPreloadMiniPoolSurfaces, spool_mb, handoff ? 1 : 0, first,
                   network_ms, demux_ms, read_decode_ms, render_ms, ms_since(start));
        return true;
    } catch (const std::exception& e) {
        last_error_ = e.what();
        std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
        preload_.reset();
        d3d11_.reset();
        return false;
    }
}

bool Player::can_promote() const {
    return preload_ && !state_ && preload_->handoff_ready && preload_->has_frame;
}

bool Player::promote(double volume) {
    if (!preload_ || state_) { last_error_ = "promote: no preload ticket"; return false; }
    if (!preload_->handoff_ready) { last_error_ = "promote: packet spool overflow"; return false; }
    try {
        wait_for_promote_headroom(preload_->video_width, preload_->video_height);
        Demuxer& demuxer = *preload_->demuxer;
        AVStream *vstream = nullptr, *astream = nullptr;
        for (unsigned i = 0; i < demuxer.context()->nb_streams; ++i) {
            AVStream* s = demuxer.context()->streams[i];
            if (!s) continue;
            if (s->index == preload_->video_index) vstream = s;
            if (s->index == preload_->audio_index) astream = s;
        }
        if (!vstream) throw std::runtime_error("promote: no video AVStream");
        std::unique_lock<std::mutex> d3d_life(D3d11Context::lifecycle_mutex());
        if (!d3d11_) d3d11_ = D3d11Context::create();
        auto video_decoder = D3d11vaDecoder::create(vstream, d3d11_->clone());

        auto state = std::make_unique<State>();
        state->renderer = std::move(preload_->renderer);
        state->video_index = preload_->video_index;
        state->audio_index = preload_->audio_index;
        state->video_width = preload_->video_width;
        state->video_height = preload_->video_height;
        state->time_base = preload_->time_base;
        state->audio_time_base = astream ? av_ratio(astream->time_base) : 0.0;
        state->duration = preload_->duration;
        state->max_audio_seconds = std::max(0.1, config_.max_audio_seconds);
        state->wall_start = std::chrono::steady_clock::now();
        state->first_frame = true; // preload first frame is already on the swapchain
        state->position = std::max(0.0, preload_->first_pts_seconds);
        state->clock_base = 0.0;
        volume_ = volume;
        if (astream && !std::getenv("WDY_DIAG_NO_AUDIO")) {
            try { state->audio_decoder = std::make_unique<AudioDecoder>(AudioDecoder::create(astream)); }
            catch (...) { state->audio_decoder.reset(); }
        }
        if (state->audio_decoder) {
            try { state->audio_sink = AudioSink::create(48000, 2); state->audio_sink->set_volume(volume); }
            catch (...) { state->audio_sink.reset(); }
        }
        auto prefix = std::move(preload_->spool);
        state->demux = DemuxWorker::spawn(preload_->demuxer, config_.max_packet_bytes,
                                          32 * 1024 * 1024, std::move(prefix));
        state->demux_cancel = state->demux.cancel_handle();
        state->decode = DecodeWorker::spawn(std::move(video_decoder),
                                            std::max((size_t)1, config_.max_video_frames));
        preload_.reset();
        state_ = std::move(state);
        d3d_life.unlock();
        {
            std::lock_guard<std::mutex> lock(cancel_mu_);
            state_cancel_ = state_->demux_cancel;
            preload_cancel_.reset();
        }
        paused_ = true;
        apply_pending_content_rect();
        apply_super_resolution();
        stats().sources_created.fetch_add(1);
        native_log("promote %.80s: full pool ready at %.2fs", path_.c_str(), state_->position);
        return true;
    } catch (const std::exception& e) {
        last_error_ = e.what();
        return false;
    }
}

void Player::suspend() {
    if (!state_ || state_->suspended) return;
    auto& s = *state_;
    s.position = std::max(0.0, position_seconds());
    pending_seek_.reset();
    if (s.demux_cancel) s.demux_cancel->store(true);
    s.demux.stop();
    s.decode.stop();
    // 扣下保险票据：DemuxWorker 停下后把它已经打开的 Demuxer 交回来，
    // resume 时直接 seek 回原地续播（回滑 100ms 量级），不必重走网络 open。
    // 票据随 state_ 一起活到本页真正卸载（Open/Stop/Dispose）。
    s.parked_demux = s.demux.take_demuxer();
    s.parked_pos = s.position;
    s.demux_cancel.reset();
    // Drop the worker objects themselves so their queues (decoded frames pin
    // the D3D11VA texture array; demux packets hold bytes) are released.
    s.demux = DemuxWorker();
    s.decode = DecodeWorker();
    if (s.renderer) s.renderer->release_input_views();
    s.held_frames.clear();
    s.retry_frame.reset();
    s.audio_sink.reset();
    s.audio_decoder.reset();
    s.eof = false;
    s.seek_in_flight = false;
    s.suspended = true;
    s.clock_base = s.position;
    suspended_ = true;
    paused_ = true;
    // Hand the released pool's driver commit back to the OS right now; the
    // swapchain/frozen frame stays (same device).
    s.renderer->trim_device_memory();
    native_log("suspend %.80s: pos=%.2f", path_.c_str(), s.position);
}

bool Player::resume() {
    if (!state_ || !state_->suspended || path_.empty()) return false;
    auto& s = *state_;
    auto resume_start = Clock::now();
    try {
        if (!d3d11_) {
            std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
            if (!d3d11_) d3d11_ = D3d11Context::create();
        }
        double resume_pos = std::max(0.0, s.position);
        // 回滑票据：suspend 时扣下的 Demuxer 还开着（AVFormatContext + range
        // 会话），直接 seek 回原地就能重新解码，省掉网络 open/find_stream_info。
        // 票据失效（URL 过期、连接被掐）就丢掉它退回冷 open。
        std::shared_ptr<Demuxer> demux_ptr = std::move(s.parked_demux);
        bool from_ticket = demux_ptr != nullptr;
        if (from_ticket) {
            try {
                demux_ptr->cancel_handle()->store(false);
                demux_ptr->seek(resume_pos);
            } catch (const std::exception& e) {
                native_log("resume ticket 失效(seek): %.60s · %s", path_.c_str(), e.what());
                demux_ptr.reset();
                from_ticket = false;
            }
        }
        if (!demux_ptr) demux_ptr = std::make_shared<Demuxer>(Demuxer::open(path_));
        Demuxer& demuxer = *demux_ptr;
        const StreamInfo* v = demuxer.info().video();
        if (!v) throw std::runtime_error("no video stream");
        const StreamInfo* a = demuxer.info().audio();
        AVStream* vstream = nullptr;
        AVStream* astream = nullptr;
        for (unsigned i = 0; i < demuxer.context()->nb_streams; ++i) {
            AVStream* st = demuxer.context()->streams[i];
            if (!st) continue;
            if (st->index == v->index) vstream = st;
            if (a && st->index == a->index) astream = st;
        }
        if (!vstream) throw std::runtime_error("no video AVStream");
        D3d11vaDecoder video_decoder = [&] {
            std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
            return D3d11vaDecoder::create(vstream, d3d11_->clone());
        }();
        s.audio_decoder.reset();
        s.audio_sink.reset();
        if (astream && !std::getenv("WDY_DIAG_NO_AUDIO")) {
            try { s.audio_decoder = std::make_unique<AudioDecoder>(AudioDecoder::create(astream)); }
            catch (...) { s.audio_decoder.reset(); }
        }
        s.time_base = av_ratio(v->time_base);
        s.audio_time_base = a ? av_ratio(a->time_base) : 0.0;
        s.video_width = v->width;
        s.video_height = v->height;
        s.duration = v->duration_seconds;
        if (from_ticket) {
            // demux 已经 seek 到位：以新 generation 直接起线程（skip_seek），
            // 解码从关键帧开始，tick 会补跳到 resume_pos。
            s.packet_generation = s.generation = 1;
            s.demux = DemuxWorker::spawn(demux_ptr, config_.max_packet_bytes,
                                         32 * 1024 * 1024, {}, s.generation);
            s.demux_cancel = s.demux.cancel_handle();
            s.decode = DecodeWorker::spawn(std::move(video_decoder),
                                           std::max((size_t)1, config_.max_video_frames));
            s.begin_seek(resume_pos);
        } else {
            s.demux = DemuxWorker::spawn(demux_ptr, config_.max_packet_bytes,
                                         32 * 1024 * 1024);
            s.demux_cancel = s.demux.cancel_handle();
            s.decode = DecodeWorker::spawn(std::move(video_decoder),
                                           std::max((size_t)1, config_.max_video_frames));
            s.generation = 0;
            s.do_seek(resume_pos);
        }
        // Feed keyframe preroll to the hardware while WASAPI opens.
        if (from_ticket && s.audio_decoder) {
            s.demux.wait_for_preroll();
            s.pump_packets(true);
        }
        if (s.audio_decoder) {
            try { s.audio_sink = AudioSink::create(48000, 2); s.audio_sink->set_volume(volume_); }
            catch (...) { s.audio_sink.reset(); }
        }
        s.pending_frame = from_ticket ? "resume-ticket" : "resume-reopen";
        s.first_frame_start = resume_start;
        s.suspended = false;
        suspended_ = false;
        paused_ = true;
        {
            std::lock_guard<std::mutex> lock(cancel_mu_);
            state_cancel_ = s.demux_cancel;
        }
        apply_pending_content_rect();
        apply_super_resolution();
        stats().sources_created.fetch_add(1);
        native_log("resume %.80s: pos=%.2f ticket=%d", path_.c_str(), resume_pos, from_ticket ? 1 : 0);
        return true;
    } catch (const std::exception& e) {
        last_error_ = e.what();
        return false;
    }
}

bool Player::render_tick() {
    struct TickGuard {
        Player* self;
        std::chrono::steady_clock::time_point t0;
        ~TickGuard() {
            self->record_tick_ms(std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - t0).count());
        }
    } tick_guard{this, std::chrono::steady_clock::now()};
    if (!state_ || state_->suspended) return true;
    auto& s = *state_;
    if (pending_seek_) {
        s.retries = 0;
        s.do_seek(*pending_seek_);
        pending_seek_.reset();
    }
    if (s.failed) return false;
    auto err = s.tick(paused_);
    if (err.empty()) return true;
    if (s.retries < 2 && (err.starts_with("demux:") || err.starts_with("seek:"))) {
        ++s.retries;
        native_log("reconnect attempt=%u position=%.3f reason=%s", s.retries, s.position, err.c_str());
        s.do_seek(s.position, true);
        return true;
    }
    s.failed = true;
    s.seek_in_flight = false;
    s.set_paused(true);
    last_error_ = err;
    return false;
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
    if (state_ && state_->renderer) {
        state_->renderer->resize(c.width, c.height);
        state_->renderer->set_matrix_transform(c.scale_x, c.scale_y);
    } else if (preload_ && preload_->renderer) {
        preload_->renderer->resize(c.width, c.height);
        preload_->renderer->set_matrix_transform(c.scale_x, c.scale_y);
        preload_->config = c;
    }
    apply_pending_content_rect();
}
void Player::seek(double seconds) {
    if (!state_ || state_->suspended) return;
    if (state_->duration > 0.0) seconds = std::min(seconds, state_->duration);
    pending_seek_ = std::max(0.0, seconds);
    last_error_.clear();
}
bool Player::is_seeking() const {
    return pending_seek_.has_value() || (state_ && state_->seek_in_flight);
}
void Player::set_paused(bool p) {
    paused_ = p;
    if (state_ && !state_->suspended) {
        if (!p && state_->failed && !pending_seek_) seek(state_->position);
        state_->set_paused(p);
        if (!is_seeking()) {
            state_->waiting_since = {};
            state_->present_blocked = {};
            if (!p) state_->resume_wall_clock();
        }
    }
}
void Player::set_volume(double v) { volume_ = v; if (state_ && !state_->suspended) state_->set_volume(v); }
void Player::stop() {
    {
        std::lock_guard<std::mutex> lock(cancel_mu_);
        state_cancel_.reset();
        preload_cancel_.reset();
    }
    {
        std::lock_guard<std::mutex> d3d(D3d11Context::lifecycle_mutex());
        state_.reset();
        preload_.reset();
        if (d3d11_) d3d11_->trim_device();
        d3d11_.reset();
    }
    suspended_ = false;
    paused_ = false;
    last_error_.clear();
    pending_seek_.reset();
    pending_content_rect_.reset();
}

int Player::video_width() const {
    if (state_) return (int)state_->video_width;
    if (preload_) return (int)preload_->video_width;
    return 0;
}
int Player::video_height() const {
    if (state_) return (int)state_->video_height;
    if (preload_) return (int)preload_->video_height;
    return 0;
}
double Player::position_seconds() const {
    if (preload_) return preload_->first_pts_seconds;
    if (!state_) return 0.0;
    if (pending_seek_) return *pending_seek_;
    // Only advance with frames actually submitted to the swap chain.
    return std::max(0.0, state_->position);
}
double Player::duration_seconds() const {
    if (state_) return state_->duration;
    if (preload_) return preload_->duration;
    return 0.0;
}
uint64_t Player::last_presented(double& seconds) const {
    seconds = state_ ? state_->presented_pts : 0.0;
    return state_ ? state_->rendered_frames : 0;
}
bool Player::has_frame() const {
    if (preload_) return preload_->has_frame;
    return state_ && state_->first_frame;
}
int Player::get_content_rect(uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const {
    if ((!state_ && !preload_) || !pending_content_rect_) return 1;
    x = pending_content_rect_->x; y = pending_content_rect_->y;
    w = pending_content_rect_->width; h = pending_content_rect_->height;
    return 0;
}
void* Player::swap_chain_raw() const {
    IDXGISwapChain1* sc = nullptr;
    if (state_ && state_->renderer) sc = state_->renderer->swap_chain();
    else if (preload_ && preload_->renderer) sc = preload_->renderer->swap_chain();
    if (!sc) return nullptr;
    IUnknown* unk = nullptr;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&unk)))) return nullptr;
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
void Player::cancel() {
    cancel_flag_.store(true);
    // open()/open_preload() reset and reassign state_/preload_ on the worker
    // thread; reading those unique_ptrs here was a real use-after-free. Only
    // copy the independent cancel flags under the lock.
    std::shared_ptr<std::atomic<bool>> state, preload;
    {
        std::lock_guard<std::mutex> lock(cancel_mu_);
        state = state_cancel_;
        preload = preload_cancel_;
    }
    if (state) state->store(true);
    if (preload) preload->store(true);
}
void Player::apply_pending_content_rect() {
    D3d11Renderer* renderer = nullptr;
    if (state_ && state_->renderer) renderer = state_->renderer.get();
    else if (preload_ && preload_->renderer) renderer = preload_->renderer.get();
    if (!renderer) return;
    if (pending_content_rect_) {
        auto r = *pending_content_rect_;
        renderer->set_source_rect((int)r.x, (int)r.y, (int)r.width, (int)r.height);
    } else renderer->set_source_rect(0, 0, 0, 0);
}
void Player::apply_super_resolution() {
    D3d11Renderer* renderer = nullptr;
    if (state_ && state_->renderer) renderer = state_->renderer.get();
    else if (preload_ && preload_->renderer) renderer = preload_->renderer.get();
    if (renderer) renderer->set_super_resolution(sr_mode_, sr_scale_);
}

} // namespace wdy
