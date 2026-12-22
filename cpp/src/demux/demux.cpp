// libavformat demuxing (C++ port of rust demux/mod.rs, minus range_cache/queue).
// Keep comments ASCII.
#include "demux/demux.h"
#include "native_log.h"
#include <chrono>
#include "demux/range_cache.h"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace wdy {
namespace {

constexpr const char* HTTP_USER_AGENT =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/154.0.0.0 Safari/537.36 Edg/154.0.0.0";
constexpr const char* HTTP_REFERER = "https://www.douyin.com/";
constexpr const char* HTTP_RW_TIMEOUT_US = "10000000";
constexpr const char* HTTP_RECONNECT = "1";
constexpr const char* HTTP_RECONNECT_STREAMED = "1";
constexpr const char* HTTP_RECONNECT_DELAY_MAX = "5";

// FFmpeg AVIO interrupt callback: non-zero aborts blocking I/O.
extern "C" int wdy_interrupt_cb(void* opaque) {
    if (!opaque) return 0;
    return static_cast<std::atomic<bool>*>(opaque)->load() ? 1 : 0;
}

bool is_network_url(const std::string& s) {
    return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

std::string cstr(const char* p) { return p ? std::string(p) : std::string(); }

MediaType media_type_of(int raw) {
    switch (raw) {
        case 0: return MediaType::Video;
        case 1: return MediaType::Audio;
        case 2: return MediaType::Subtitle;
        case 3: return MediaType::Data;
        case 4: return MediaType::Attachment;
        default: return MediaType::Other;
    }
}

// RAII for an AVDictionary (options passed to avformat_open_input/avio_open2).
struct DictGuard {
    AVDictionary* d = nullptr;
    const FfmpegApi* api = nullptr;
    ~DictGuard() { if (d && api) api->av_dict_free(&d); }
};

} // namespace

Demuxer Demuxer::open(const std::string& path) {
    return open_with_headers(path, {});
}

Demuxer Demuxer::open_with_headers(const std::string& path, const HeaderList& headers) {
    return open_impl(path, headers);
}

Demuxer Demuxer::open_impl(const std::string& path, const HeaderList& headers,
                           std::shared_ptr<std::atomic<bool>> shared_cancel) {
    Demuxer self;
    self.ffmpeg_ = &Ffmpeg::ensure_loaded();
    const FfmpegApi& api = self.ffmpeg_->api();
    self.path_ = path;
    self.headers_ = headers;
    self.is_network_ = is_network_url(path);
    // Use the caller's cancel flag BEFORE avio_open2 copies the callback+opaque
    // (FFmpeg 8.1 copies AVIOInterruptCB by value). Replacing it after open
    // would leave FFmpeg holding a dangling pointer (review P1).
    self.cancel_ = shared_cancel ? shared_cancel : std::make_shared<std::atomic<bool>>(false);
    self.interrupt_ = std::make_unique<AVIOInterruptCB>();
    self.interrupt_->callback = wdy_interrupt_cb;
    self.interrupt_->opaque = self.cancel_.get();

    // Validate headers (CR/LF injection guard) and assemble the UA/Referer.
    std::string user_agent = HTTP_USER_AGENT;
    std::string referer = HTTP_REFERER;
    std::string extra;
    for (const auto& kv : headers) {
        if (kv.first.find_first_of("\r\n") != std::string::npos ||
            kv.second.find_first_of("\r\n") != std::string::npos) {
            throw FfmpegError("HTTP header contains CR/LF");
        }
        std::string lower = kv.first;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower == "user-agent") user_agent = kv.second;
        else if (lower == "referer") referer = kv.second;
        else extra += kv.first + ": " + kv.second + "\r\n";
    }

    DictGuard opts;
    opts.api = &api;
    // avformat_network_init is a process-wide one-shot; concurrent opens
    // (several stages switching at once) must not race its global TLS/network
    // setup. Call it exactly once.
    static std::once_flag net_init_once;
    std::call_once(net_init_once, [&] { api.avformat_network_init(); });
    auto set = [&](const char* key, const char* value) {
        api.av_dict_set(&opts.d, key, value, 0);
    };
    set("user_agent", user_agent.c_str());
    set("referer", referer.c_str());
    set("rw_timeout", HTTP_RW_TIMEOUT_US);
    set("reconnect", HTTP_RECONNECT);
    set("reconnect_streamed", HTTP_RECONNECT_STREAMED);
    set("reconnect_delay_max", HTTP_RECONNECT_DELAY_MAX);
    if (!extra.empty()) set("headers", extra.c_str());

    AVPacket* dummy = nullptr; // unused; keeps symbol references minimal
    (void)dummy;

    AVFormatContext* ctx = nullptr;
    int code = 0;
    if (self.is_network_) {
        // Pre-open HTTP AVIO so headers/timeout apply before probing.
        ctx = api.avformat_alloc_context();
        if (!ctx) { throw FfmpegError("avformat_alloc_context returned null"); }
        auto network_start = std::chrono::steady_clock::now();
        int io_code = api.avio_open2(&self.io_, path.c_str(), AVIO_FLAG_READ,
                                     self.interrupt_.get(), &opts.d);
        self.info_.network_open_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - network_start).count();
        if (io_code < 0) {
            api.avformat_free_context(ctx);
            std::string msg = self.ffmpeg_->error_string(io_code);
            if (self.io_) { api.avio_closep(&self.io_); }
            throw FfmpegError("avio_open2 failed: " + msg);
        }
        // Range read-through cache: when the URL carries a cache identity,
        // swap in a custom AVIO that serves block hits from disk and pulls
        // whole blocks from this same network context on misses. Unknown URLs
        // keep the plain network path unchanged.
        RangeReader* range_reader = nullptr;
        AVIOContext* range_avio = create_range_avio(path, self.io_, api, range_reader);
        if (range_avio) {
            self.network_io_ = self.io_;
            self.io_ = range_avio;
            self.range_avio_ = range_avio;
            self.range_reader_ = range_reader;
        }
        ctx->pb = self.io_;
        code = api.avformat_open_input(&ctx, path.c_str(), nullptr, &opts.d);
    } else {
        code = api.avformat_open_input(&ctx, path.c_str(), nullptr, &opts.d);
    }
    self.context_ = ctx;

    if (code < 0 || !ctx) {
        std::string msg = self.ffmpeg_->error_string(code);
        // release() distinguishes a custom range AVIO from the network handle.
        throw FfmpegError("avformat_open_input failed: " + msg);
    }

    try {
        self.build_info();
    } catch (...) {
        self.release();
        throw;
    }
    return self;
}

void Demuxer::build_info() {
    const FfmpegApi& api = ffmpeg_->api();
    int rc = api.avformat_find_stream_info(context_, nullptr);
    if (rc < 0) throw FfmpegError(std::string("find_stream_info: ") + ffmpeg_->error_string(rc));

    AVInputFormat* fmt = const_cast<AVInputFormat*>(context_->iformat);
    info_.path = path_;
    info_.format_name = fmt ? cstr(fmt->name) : std::string();
    info_.format_long_name = fmt ? cstr(fmt->long_name) : std::string();
    int64_t dur = context_->duration;
    if (dur > 0 && dur != INT64_MIN) {
        info_.has_duration = true;
        info_.duration_seconds = (double)dur / AV_TIME_BASE;
    }
    info_.streams.clear();
    if (context_->streams) {
        for (unsigned i = 0; i < context_->nb_streams; ++i) {
            AVStream* s = context_->streams[i];
            if (!s) continue;
            info_.streams.push_back(stream_info(s));
        }
    }
    // Best video/audio stream index (position into info_.streams).
    auto best = [&](int media_type) -> int {
        int idx = api.av_find_best_stream(context_, media_type, -1, -1, nullptr, 0);
        if (idx < 0) return -1;
        for (size_t i = 0; i < info_.streams.size(); ++i)
            if (info_.streams[i].index == idx) return (int)i;
        return -1;
    };
    info_.video_stream = best(AVMEDIA_TYPE_VIDEO);
    info_.audio_stream = best(AVMEDIA_TYPE_AUDIO);
    if (!info_.has_duration) {
        for (const auto& s : info_.streams)
            if (s.has_duration && (!info_.has_duration || s.duration_seconds > info_.duration_seconds)) {
                info_.has_duration = true;
                info_.duration_seconds = s.duration_seconds;
            }
    }
}

StreamInfo Demuxer::stream_info(AVStream* stream, AVCodec* /*dummy*/) {
    StreamInfo out;
    out.index = stream->index;
    out.time_base = stream->time_base;
    AVCodecParameters* cp = stream->codecpar;
    if (cp) {
        out.media_type = media_type_of(cp->codec_type);
        out.codec_id = cp->codec_id;
        out.width = (uint32_t)std::max(0, cp->width);
        out.height = (uint32_t)std::max(0, cp->height);
        out.sample_rate = (uint32_t)std::max(0, cp->sample_rate);
        out.channels = (uint32_t)std::max(0, cp->ch_layout.nb_channels);
        out.format = cp->format;
        out.profile = cp->profile;
        out.level = cp->level;
        out.bit_rate = cp->bit_rate;
        const FfmpegApi& api = Ffmpeg::ensure_loaded().api();
        if (cp->codec_id >= 0) out.codec_name = cstr(api.avcodec_get_name(cp->codec_id));
        AVRational fr = cp->framerate;
        if (out.media_type == MediaType::Video && av_ratio_valid(fr)) {
            out.has_frame_rate = true;
            out.frame_rate = fr;
        }
    } else {
        out.codec_id = -1;
        out.format = -1;
    }
    if (stream->duration > 0 && stream->duration != INT64_MIN && av_ratio_valid(out.time_base)) {
        out.has_duration = true;
        out.duration_seconds = (double)stream->duration * av_ratio(out.time_base);
    }
    if (out.media_type == MediaType::Video && !out.has_frame_rate) {
        // Fallback: avg_frame_rate @88, r_frame_rate @204 (pinned by static_assert).
        for (size_t off : {(size_t)88, (size_t)204}) {
            AVRational r = *reinterpret_cast<AVRational*>(reinterpret_cast<uint8_t*>(stream) + off);
            if (av_ratio_valid(r)) { out.has_frame_rate = true; out.frame_rate = r; break; }
        }
    }
    return out;
}

void Demuxer::seek(double seconds) {
    int64_t target = (int64_t)(std::max(0.0, seconds) * (double)AV_TIME_BASE);
    const FfmpegApi& api = ffmpeg_->api();
    int code = api.avformat_seek_file(context_, -1, INT64_MIN, target, target, AVSEEK_FLAG_BACKWARD);
    if (code < 0) throw FfmpegError(std::string("seek: ") + ffmpeg_->error_string(code));
    if (!std::getenv("WDY_NO_AVFORMAT_FLUSH")) api.avformat_flush(context_);
}

void Demuxer::reopen_at(double seconds) {
    if (!is_network_) { seek(seconds); return; }
    // Pass the SAME cancel flag before opening: FFmpeg copies the interrupt
    // callback+opaque at avio_open2 time, so it must point at the flag that
    // outlives this demuxer (review P1).
    Demuxer replacement = open_impl(path_, headers_, cancel_);
    replacement.seek(seconds);
    *this = std::move(replacement);
}

PacketRead Demuxer::read_packet(AVPacket* packet) {
    int code = ffmpeg_->api().av_read_frame(context_, packet);
    if (code == AVERROR_EOF) return PacketRead::Eof;
    if (code == AVERROR_EAGAIN) return PacketRead::Again;
    if (code < 0) throw FfmpegError(std::string("av_read_frame: ") + ffmpeg_->error_string(code));
    return PacketRead::Packet;
}

void Demuxer::release() {
    if (!ffmpeg_) { context_ = nullptr; io_ = nullptr; return; }
    const FfmpegApi& api = ffmpeg_->api();
    if (context_) { api.avformat_close_input(&context_); context_ = nullptr; }
    if (range_avio_) {
        // Summarise read-through cache behaviour so prefetched videos can be
        // verified from native.log (hits>0 / net small = the C# prefetch and
        // this read-through share the same block identity).
        if (range_reader_) {
            const auto& st = range_reader_->stats();
            native_log("range-cache close: hits=%llu misses=%llu disk=%.1fMB net=%.1fMB",
                       (unsigned long long)st.disk_hits, (unsigned long long)st.misses,
                       st.disk_bytes / 1048576.0, st.network_bytes / 1048576.0);
        }
        // Custom read-through AVIO: owns its av_malloc'd buffer and RangeReader.
        bool io_was_custom = (io_ == range_avio_);
        destroy_range_avio(range_avio_, range_reader_, api);
        if (io_was_custom) io_ = nullptr;
    }
    if (network_io_) {
        // Real URL connection behind the range cache.
        api.avio_closep(&network_io_);
        network_io_ = nullptr;
    }
    if (io_) {
        // avio_closep closes the underlying URL connection; avio_context_free
        // alone leaks it (verified: 12 opens -> 12 live connections).
        api.avio_closep(&io_);
        io_ = nullptr;
    }
    cancel_.reset();
    interrupt_.reset();
}

Demuxer::~Demuxer() { release(); }

Demuxer::Demuxer(Demuxer&& o) noexcept
    : context_(o.context_), io_(o.io_), range_avio_(o.range_avio_),
      range_reader_(o.range_reader_), network_io_(o.network_io_), is_network_(o.is_network_),
      path_(std::move(o.path_)), headers_(std::move(o.headers_)),
      info_(std::move(o.info_)), cancel_(std::move(o.cancel_)),
      interrupt_(std::move(o.interrupt_)), ffmpeg_(o.ffmpeg_) {
    if (interrupt_) interrupt_->opaque = cancel_ ? cancel_.get() : nullptr;
    o.context_ = nullptr; o.io_ = nullptr; o.range_avio_ = nullptr;
    o.range_reader_ = nullptr; o.network_io_ = nullptr; o.ffmpeg_ = nullptr;
}

Demuxer& Demuxer::operator=(Demuxer&& o) noexcept {
    if (this == &o) return *this;
    release();
    context_ = o.context_; io_ = o.io_; range_avio_ = o.range_avio_;
    range_reader_ = o.range_reader_; network_io_ = o.network_io_;
    is_network_ = o.is_network_;
    path_ = std::move(o.path_); headers_ = std::move(o.headers_);
    info_ = std::move(o.info_); cancel_ = std::move(o.cancel_);
    interrupt_ = std::move(o.interrupt_); ffmpeg_ = o.ffmpeg_;
    if (interrupt_) interrupt_->opaque = cancel_ ? cancel_.get() : nullptr;
    o.context_ = nullptr; o.io_ = nullptr; o.range_avio_ = nullptr;
    o.range_reader_ = nullptr; o.network_io_ = nullptr; o.ffmpeg_ = nullptr;
    return *this;
}

} // namespace wdy
