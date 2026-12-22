// D3D11VA decoder implementation. Keep comments ASCII.
#include "decode/d3d11va_decoder.h"
#include "native_stats.h"

#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <unordered_map>

namespace wdy {
namespace {

// Per-AVCodecContext surface-pool overrides (standby preload mini pool).
// Keyed by raw pointer so the hook can read it from any thread; entries are
// removed when the decoder releases or fails to open.
std::mutex g_pool_override_mu;
std::unordered_map<AVCodecContext*, int> g_pool_override;

int pool_override_for(AVCodecContext* avctx) {
    std::lock_guard<std::mutex> lk(g_pool_override_mu);
    auto it = g_pool_override.find(avctx);
    return it == g_pool_override.end() ? 0 : it->second;
}

// RAII guards for construction (disarmed on success).
struct CodecCtxGuard {
    const FfmpegApi* api = nullptr;
    AVCodecContext* p = nullptr;
    ~CodecCtxGuard() { if (p && api) api->avcodec_free_context(&p); }
};
struct BufRefGuard {
    const FfmpegApi* api = nullptr;
    AVBufferRef* p = nullptr;
    ~BufRefGuard() { if (p && api) api->av_buffer_unref(&p); }
};

// get_format hook: keep FFmpeg's choice, but when it lands on D3D11, replace
// the frame pool so textures are BIND_DECODER | BIND_SHADER_RESOURCE (renderer
// samples them directly, no per-frame copy). Failures keep FFmpeg's default.
extern "C" int wdy_get_format(AVCodecContext* avctx, const int* formats) {
    try {
        const Ffmpeg& ff = Ffmpeg::ensure_loaded();
        const FfmpegApi& api = ff.api();
        int choice = api.avcodec_default_get_format(avctx, formats);
        if (choice < 0) return choice;
        int d3d11 = api.av_get_pix_fmt("d3d11");
        if (choice != d3d11) return choice;

        AVBufferRef* device = codec_hw_device_ctx(avctx);
        if (!device) return choice;
        AVBufferRef* frames = nullptr;
        int code = api.avcodec_get_hw_frames_parameters(avctx, device, choice, &frames);
        if (code < 0 || !frames) {
            std::fprintf(stderr, "D3D11VA frames pool: keeping default (%d)\n", code);
            return choice;
        }
        BufRefGuard frames_guard{&api, frames};
        AVHWFramesContext* fctx = reinterpret_cast<AVHWFramesContext*>(frames->data);
        AVD3D11VAFramesContext* hwctx = fctx ? reinterpret_cast<AVD3D11VAFramesContext*>(fctx->hwctx) : nullptr;
        if (!hwctx) {
            std::fprintf(stderr, "D3D11VA frames pool: no hwctx, keeping default\n");
            return choice;
        }
        hwctx->bind_flags = 0x200 | 0x8; // D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE
        int forced_pool = pool_override_for(avctx);
        if (forced_pool <= 0) {
            // 诊断：WDY_DIAG_POOL_SIZE 覆盖池面数（验证「小池解首帧」可行性用）。
            if (const char* pool_env = std::getenv("WDY_DIAG_POOL_SIZE")) {
                forced_pool = std::atoi(pool_env);
            }
        }
        if (forced_pool > 0) fctx->initial_pool_size = forced_pool;
        code = api.av_hwframe_ctx_init(frames);
        if (code < 0) {
            std::fprintf(stderr, "D3D11VA frames pool: av_hwframe_ctx_init failed (%d: %s)\n",
                         code, ff.error_string(code).c_str());
            return choice;
        }
        // libavcodec takes ownership of this reference.
        AVBufferRef** slot = codec_hw_frames_ctx_slot(avctx);
        if (*slot) api.av_buffer_unref(slot);
        *slot = frames;
        frames_guard.p = nullptr; // transferred
        return choice;
    } catch (...) {
        return -1;
    }
}

} // namespace

DecodedFrame::~DecodedFrame() {
    if (frame_) {
        ffmpeg_->api().av_frame_unref(frame_);
        ffmpeg_->api().av_frame_free(&frame_);
    }
}
DecodedFrame& DecodedFrame::operator=(DecodedFrame&& o) noexcept {
    if (this != &o) {
        if (frame_) { ffmpeg_->api().av_frame_unref(frame_); ffmpeg_->api().av_frame_free(&frame_); }
        frame_ = o.frame_; ffmpeg_ = o.ffmpeg_; o.frame_ = nullptr;
    }
    return *this;
}
std::string DecodedFrame::pixel_format_name() const {
    if (!frame_) return {};
    const char* n = ffmpeg_->api().av_get_pix_fmt_name(frame_->format);
    return n ? n : "";
}
int64_t DecodedFrame::pts() const {
    if (!frame_) return 0;
    return *reinterpret_cast<int64_t*>(reinterpret_cast<uint8_t*>(frame_) + AVFRAME_OFFSET_PTS);
}
DecodedFrame::Texture DecodedFrame::d3d11_texture() const {
    if (!frame_ || !frame_->data[0]) return {nullptr, 0};
    // A non-null data[0] is NOT enough: software frames (yuv420p etc.) also
    // have data[0], but it is a CPU pixel pointer, not ID3D11Texture2D. L3
    // would reinterpret it as a COM texture and crash (review P1). Only the
    // D3D11 hw pixel format has data[0]=texture / data[1]=array slice.
    const char* fmt = ffmpeg_->api().av_get_pix_fmt_name(frame_->format);
    if (!fmt || std::strcmp(fmt, "d3d11") != 0) return {nullptr, 0};
    return {reinterpret_cast<void*>(frame_->data[0]), (size_t)frame_->data[1]};
}

D3d11vaDecoder D3d11vaDecoder::create(AVStream* stream, std::unique_ptr<D3d11Context> ctx,
                                      int pool_override) {
    if (!stream) throw DecoderError("null AVStream");
    AVCodecParameters* cp = stream->codecpar;
    if (!cp) throw DecoderError("stream has no AVCodecParameters");

    const Ffmpeg& ff = Ffmpeg::ensure_loaded();
    const FfmpegApi& api = ff.api();
    int codec_id = cp->codec_id;
    // Normalize HEVC id across FFmpeg 8/9 header mismatch.
    if (codec_id == 172 && !api.avcodec_find_decoder(172)) codec_id = 173;
    const AVCodec* decoder = api.avcodec_find_decoder(codec_id);
    if (!decoder) throw DecoderError("no FFmpeg decoder for codec id " + std::to_string(codec_id));

    AVCodecContext* raw = api.avcodec_alloc_context3(decoder);
    if (!raw) throw DecoderError("avcodec_alloc_context3 returned null");
    CodecCtxGuard cc_guard{&api, raw};
    int code = api.avcodec_parameters_to_context(raw, cp);
    if (code < 0) throw DecoderError(std::string("parameters_to_context: ") + ff.error_string(code));

    // Scale decoder surface pool with coded long side. 4K (>=3000) measured
    // with extra=8 (24 surfaces = 298MB): 8s HEVC 4K playback + suspend/resume
    // clean, no get_buffer failures; 20 surfaces already starves HEVC. That
    // trims ~96MB off the 4K full pool vs the old 16.
    int coded_long = cp->width > cp->height ? cp->width : cp->height;
    if (coded_long < 0) coded_long = 0;
    int64_t extra = coded_long >= 3000 ? 8 : (coded_long >= 1900 ? 12 : 8);
    code = api.av_opt_set_int(raw, "extra_hw_frames", extra, 0);
    if (code < 0) throw DecoderError(std::string("extra_hw_frames: ") + ff.error_string(code));

    // Wrap OUR ID3D11Device so decode + render share one device.
    AVBufferRef* hw = api.av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!hw) throw DecoderError("av_hwdevice_ctx_alloc returned null");
    BufRefGuard hw_guard{&api, hw};
    AVHWDeviceContext* dc = reinterpret_cast<AVHWDeviceContext*>(hw->data);
    if (!dc) throw DecoderError("D3D11VA hw device context null");
    AVD3D11VADeviceContext* va = reinterpret_cast<AVD3D11VADeviceContext*>(dc->hwctx);
    if (!va) throw DecoderError("D3D11VA hwctx null");
    // AddRef: FFmpeg will unref this when the hw device context is freed.
    ctx->device()->AddRef();
    va->device = ctx->device();
    code = api.av_hwdevice_ctx_init(hw);
    if (code < 0) throw DecoderError(std::string("hwdevice_ctx_init: ") + ff.error_string(code));

    AVBufferRef* dev_ref = api.av_buffer_ref(hw);
    if (!dev_ref) throw DecoderError("av_buffer_ref(hw) returned null");
    codec_set_hw_device_ctx(raw, dev_ref); // codec owns dev_ref after this
    codec_set_get_format(raw, wdy_get_format);
    if (pool_override > 0) {
        std::lock_guard<std::mutex> lk(g_pool_override_mu);
        g_pool_override[raw] = pool_override;
    }

    code = api.avcodec_open2(raw, decoder, nullptr);
    if (code < 0) {
        { std::lock_guard<std::mutex> lk(g_pool_override_mu); g_pool_override.erase(raw); }
        throw DecoderError(std::string("avcodec_open2: ") + ff.error_string(code));
    }

    D3d11vaDecoder out;
    out.ffmpeg_ = &ff;
    out.d3d11_ = std::move(ctx);
    out.codec_context_ = raw; cc_guard.p = nullptr;     // ownership transferred
    out.hw_device_ = hw; hw_guard.p = nullptr;          // base ref kept alive
    out.coded_width_ = cp->width;
    out.coded_height_ = cp->height;
    out.counted_ = true;
    bump_counter(stats().decoders, stats().decoders_peak, 1);
    stats().decoders_created.fetch_add(1);
    // Estimate the decoder's D3D11VA surface pool footprint (NV12 1.5 B/px, 10-bit 2 B/px).
    AVBufferRef** frames_slot = codec_hw_frames_ctx_slot(raw);
    AVBufferRef* frames_ref = frames_slot ? *frames_slot : nullptr;
    if (frames_ref) {
        if (auto* fctx = reinterpret_cast<AVHWFramesContext*>(frames_ref->data)) {
            const char* sw_name = api.av_get_pix_fmt_name(fctx->sw_format);
            std::string name = sw_name ? sw_name : "";
            bool ten_bit = name.find("p010") != std::string::npos ||
                           name.find("p016") != std::string::npos ||
                           name.find("10le") != std::string::npos ||
                           name.find("10be") != std::string::npos;
            double bpp = ten_bit ? 2.0 : 1.5;
            long long pool = fctx->initial_pool_size > 0 ? fctx->initial_pool_size : 0;
            long long bytes = (long long)((double)fctx->width * fctx->height * bpp * (double)pool);
            out.surface_bytes_ = bytes;
            stats().surface_bytes.fetch_add(bytes);
        }
    }
    if (out.surface_bytes_ == 0) {
        // The D3D11VA pool is created lazily on the first packet (get_format
        // runs inside decode), so at create time hw_frames_ctx is still empty.
        // Estimate the pool footprint for the stats line instead.
        int surfaces = pool_override > 0 ? pool_override : (int)(extra + 20);
        if (surfaces < 1) surfaces = 1;
        long long bytes = (long long)cp->width * cp->height * 3 / 2 * surfaces;
        out.surface_bytes_ = bytes;
        stats().surface_bytes.fetch_add(bytes);
    }
    return out;
}

void D3d11vaDecoder::send_packet(const AVPacket* packet, bool discard_nonref) {
    auto lock = d3d11_->lock_device();
    const auto& api = ffmpeg_->api();
    constexpr int AVDISCARD_NONREF = 8, AVDISCARD_DEFAULT = 0;
    if (discard_nonref) api.av_opt_set_int(codec_context_, "skip_frame", AVDISCARD_NONREF, 0);
    int code = api.avcodec_send_packet(codec_context_, packet);
    if (discard_nonref) api.av_opt_set_int(codec_context_, "skip_frame", AVDISCARD_DEFAULT, 0);
    if (code < 0) throw DecoderError(std::string("send_packet: ") + ffmpeg_->error_string(code));
}
DecodedFrame D3d11vaDecoder::receive_frame() {
    auto lock = d3d11_->lock_device();
    const FfmpegApi& api = ffmpeg_->api();
    AVFrame* f = api.av_frame_alloc();
    if (!f) throw DecoderError("av_frame_alloc returned null");
    int code = api.avcodec_receive_frame(codec_context_, f);
    if (code == AVERROR_EAGAIN || code == AVERROR_EOF) {
        api.av_frame_free(&f);
        throw FrameUnavailable(code == AVERROR_EAGAIN ? "EAGAIN" : "EOF");
    }
    if (code < 0) {
        api.av_frame_free(&f);
        throw DecoderError(std::string("receive_frame: ") + ffmpeg_->error_string(code));
    }
    return DecodedFrame(f, ffmpeg_);
}
void D3d11vaDecoder::flush() {
    auto lock = d3d11_->lock_device();
    int code = ffmpeg_->api().avcodec_send_packet(codec_context_, nullptr);
    if (code < 0 && code != AVERROR_EOF)
        throw DecoderError(std::string("send_packet(NULL): ") + ffmpeg_->error_string(code));
}
void D3d11vaDecoder::flush_buffers() {
    auto lock = d3d11_->lock_device();
    ffmpeg_->api().avcodec_flush_buffers(codec_context_);
}
void D3d11vaDecoder::release() {
    if (codec_context_) {
        std::lock_guard<std::mutex> lk(g_pool_override_mu);
        g_pool_override.erase(codec_context_);
    }
    if (counted_) {
        bump_counter(stats().decoders, stats().decoders_peak, -1);
        stats().surface_bytes.fetch_sub(surface_bytes_);
        counted_ = false;
        surface_bytes_ = 0;
    }
    if (codec_context_) { ffmpeg_->api().avcodec_free_context(&codec_context_); }
    if (hw_device_) { ffmpeg_->api().av_buffer_unref(&hw_device_); }
    codec_context_ = nullptr; hw_device_ = nullptr; ffmpeg_ = nullptr;
}
D3d11vaDecoder::~D3d11vaDecoder() { release(); }
D3d11vaDecoder::D3d11vaDecoder(D3d11vaDecoder&& o) noexcept
    : ffmpeg_(o.ffmpeg_), d3d11_(std::move(o.d3d11_)), hw_device_(o.hw_device_),
      codec_context_(o.codec_context_), coded_width_(o.coded_width_), coded_height_(o.coded_height_),
      surface_bytes_(o.surface_bytes_), counted_(o.counted_) {
    o.hw_device_ = nullptr; o.codec_context_ = nullptr; o.ffmpeg_ = nullptr;
    o.surface_bytes_ = 0; o.counted_ = false;
}
D3d11vaDecoder& D3d11vaDecoder::operator=(D3d11vaDecoder&& o) noexcept {
    if (this == &o) return *this;
    release();
    ffmpeg_ = o.ffmpeg_; d3d11_ = std::move(o.d3d11_);
    hw_device_ = o.hw_device_; codec_context_ = o.codec_context_;
    coded_width_ = o.coded_width_; coded_height_ = o.coded_height_;
    surface_bytes_ = o.surface_bytes_; counted_ = o.counted_;
    o.hw_device_ = nullptr; o.codec_context_ = nullptr; o.ffmpeg_ = nullptr;
    o.surface_bytes_ = 0; o.counted_ = false;
    return *this;
}

} // namespace wdy
