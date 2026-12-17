// FFmpeg 8 (avformat-62/avcodec-62/avutil-60) C ABI surface used by the player.
// Transcribed from rust/crates/windouyin-player/src/ffmpeg/types.rs.
// Do NOT include the repo's vendored FFmpeg 63 headers here -- its ABI differs
// from the FFmpeg 8 DLLs the app ships (e.g. AV_CODEC_ID_HEVC 172 vs 173).
// Field order is pinned by static_assert against the same offsets the Rust
// offsetof tests lock, so a header/DLL mismatch fails at compile time.
#pragma once

#include <cstdint>
#include <cstddef>

extern "C" {
struct AVFormatContext;
struct AVIOContext;
struct AVIOInterruptCB;
struct AVInputFormat;
struct AVStream;
struct AVCodecParameters;
struct AVCodecContext;
struct AVCodec;
struct AVFrame;
struct AVPacket;
struct AVBufferRef;
struct AVDictionary;
struct AVRational;
struct AVChannelLayout;
struct AVHWDeviceContext;
struct AVHWFramesContext;
struct AVD3D11VAFramesContext;
struct AVD3D11VADeviceContext;
struct SwrContext;
}

using c_int = int;
using c_uint = unsigned int;

constexpr int64_t AV_TIME_BASE = 1000000;
constexpr int64_t AV_NOPTS_VALUE = INT64_MIN;
constexpr c_int AVMEDIA_TYPE_VIDEO = 0;
constexpr c_int AVMEDIA_TYPE_AUDIO = 1;
constexpr c_int AV_HWDEVICE_TYPE_D3D11VA = 7;
constexpr c_int AVIO_FLAG_READ = 1;
constexpr c_int AVERROR_EOF = -541478725;
constexpr c_int AVERROR_EAGAIN = -11;
constexpr c_int AV_SAMPLE_FMT_FLT = 3;

// Heart of the ABI: FFmpeg 8 struct prefixes. Field order must match the DLL.
struct AVRational { c_int num; c_int den; };
inline double av_ratio(AVRational r) {
    return r.den == 0 ? 0.0 : (double)r.num / (double)r.den;
}
inline bool av_ratio_valid(AVRational r) { return r.num != 0 && r.den != 0; }

// AVSEEK_FLAG_BACKWARD: land on the keyframe at/before the target.
constexpr c_int AVSEEK_FLAG_BACKWARD = 1;

struct AVChannelLayout {
    c_int order;
    c_int nb_channels;
    uint64_t u;
    void* opaque;
};

struct AVInputFormat {
    const char* name;
    const char* long_name;
};

// AVIOInterruptCB: cancellation callback + opaque (needed by L2 network AVIO).
struct AVIOInterruptCB {
    c_int (*callback)(void*);
    void* opaque;
};

// AVFormatContext prefix through duration (L2 demux reads nb_streams/streams/
// duration/url). Offsets pinned by the Rust offsetof tests.
struct AVFormatContext {
    const void* av_class;        // 0
    const AVInputFormat* iformat; // 8
    const void* oformat;         // 16
    void* priv_data;             // 24
    AVIOContext* pb;             // 32
    c_int ctx_flags;             // 40
    c_uint nb_streams;           // 44
    AVStream** streams;          // 48
    c_uint nb_stream_groups;     // 56
    void** stream_groups;        // 64
    c_uint nb_chapters;          // 72
    void** chapters;             // 80
    char* url;                   // 88
    int64_t start_time;          // 96
    int64_t duration;            // 104
};

// AVStream prefix through duration (L2 reads index/codecpar/time_base).
struct AVStream {
    const void* av_class;              // 0
    c_int index;                       // 8
    c_int id;                          // 12
    AVCodecParameters* codecpar;       // 16
    void* priv_data;                   // 24
    AVRational time_base;              // 32
    int64_t start_time;                // 40
    int64_t duration;                  // 48
};

static_assert(offsetof(AVFormatContext, nb_streams) == 44);
static_assert(offsetof(AVFormatContext, streams) == 48);
static_assert(offsetof(AVFormatContext, url) == 88);
static_assert(offsetof(AVFormatContext, duration) == 104);
static_assert(offsetof(AVStream, index) == 8);
static_assert(offsetof(AVStream, codecpar) == 16);
static_assert(offsetof(AVStream, time_base) == 32);
static_assert(offsetof(AVStream, start_time) == 40);
static_assert(offsetof(AVStream, duration) == 48);

struct AVCodecParameters {
    c_int codec_type;
    c_int codec_id;
    uint32_t codec_tag;
    uint8_t* extradata;
    c_int extradata_size;
    void* coded_side_data;
    c_int nb_coded_side_data;
    c_int format;
    int64_t bit_rate;
    c_int bits_per_coded_sample;
    c_int bits_per_raw_sample;
    c_int profile;
    c_int level;
    c_int width;
    c_int height;
    AVRational sample_aspect_ratio;
    AVRational framerate;
    c_int field_order;
    c_int color_range;
    c_int color_primaries;
    c_int color_trc;
    c_int color_space;
    c_int chroma_location;
    c_int video_delay;
    AVChannelLayout ch_layout;
    c_int sample_rate;
};

struct AVFrame {
    uint8_t* data[8];
    c_int linesize[8];
    uint8_t** extended_data;
    c_int width;
    c_int height;
    c_int nb_samples;
    c_int format;
    // NOTE: pts is NOT read via a direct field here (Rust uses a byte offset,
    // since AVFrame layout has more fields before pts). Use frame_pts() below.
};

struct AVPacket {
    void* buf;
    int64_t pts;
    int64_t dts;
    uint8_t* data;
    c_int size;
    c_int stream_index;
    c_int flags;
    void* side_data;
    c_int side_data_elems;
    int64_t duration;
};

struct AVBufferRef {
    void* buffer;
    uint8_t* data;
    size_t size;
};

struct AVHWDeviceContext {
    const void* av_class;
    c_int type;
    void* hwctx;
};

struct AVHWFramesContext {
    const void* av_class;
    AVBufferRef* device_ref;
    AVHWDeviceContext* device_ctx;
    void* hwctx;
    void* free;
    void* user_opaque;
    void* pool;
    c_int initial_pool_size;
    c_int format;
    c_int sw_format;
    c_int width;
    c_int height;
};

struct AVD3D11VAFramesContext {
    void* texture;
    uint32_t bind_flags;
    uint32_t misc_flags;
    void* texture_infos;
};

struct AVD3D11VADeviceContext {
    void* device;
    void* device_context;
    void* video_device;
    void* video_context;
};

// AVCodecContext is opaque; we only poke a few fields at known offsets.
struct AVCodecContext {};

// Offsets (FFmpeg 8.0 x64), from rust ffmpeg/types.rs, pinned by its tests.
constexpr size_t AVSTREAM_OFFSET_AVG_FRAME_RATE = 88;
constexpr size_t AVSTREAM_OFFSET_R_FRAME_RATE = 204;
constexpr size_t AVFRAME_OFFSET_PTS = 136;
constexpr size_t AVCODECCONTEXT_OFFSET_PKT_TIMEBASE = 92;
constexpr size_t AVCODECCONTEXT_OFFSET_PIX_FMT = 136;
constexpr size_t AVCODECCONTEXT_OFFSET_GET_FORMAT = 192;
constexpr size_t AVCODECCONTEXT_OFFSET_HW_FRAMES_CTX = 552;
constexpr size_t AVCODECCONTEXT_OFFSET_HW_DEVICE_CTX = 560;

// Offset verification against the struct prefixes we define. These mirror the
// Rust `offsetof!` tests: if a future edit shifts a field, compilation fails.
static_assert(offsetof(AVCodecParameters, codec_type) == 0);
static_assert(offsetof(AVCodecParameters, codec_id) == 4);
static_assert(offsetof(AVCodecParameters, format) == 44);
static_assert(offsetof(AVCodecParameters, bit_rate) == 48);
static_assert(offsetof(AVCodecParameters, profile) == 64);
static_assert(offsetof(AVCodecParameters, width) == 72);
static_assert(offsetof(AVCodecParameters, height) == 76);
static_assert(offsetof(AVCodecParameters, ch_layout) == 128);
static_assert(offsetof(AVCodecParameters, sample_rate) == 152);
static_assert(offsetof(AVFrame, linesize) == 64);
static_assert(offsetof(AVFrame, extended_data) == 96);
static_assert(offsetof(AVFrame, width) == 104);
static_assert(offsetof(AVFrame, height) == 108);
static_assert(offsetof(AVFrame, nb_samples) == 112);
static_assert(offsetof(AVFrame, format) == 116);
static_assert(offsetof(AVPacket, buf) == 0);
static_assert(offsetof(AVPacket, pts) == 8);
static_assert(offsetof(AVPacket, dts) == 16);
static_assert(offsetof(AVPacket, data) == 24);
static_assert(offsetof(AVPacket, size) == 32);
static_assert(offsetof(AVPacket, stream_index) == 36);
static_assert(offsetof(AVPacket, flags) == 40);
static_assert(offsetof(AVPacket, duration) == 64);

// Byte-offset accessors for AVFrame.pts and opaque AVCodecContext fields.
inline int64_t frame_pts(const AVFrame* f) {
    return *reinterpret_cast<const int64_t*>(
        reinterpret_cast<const uint8_t*>(f) + AVFRAME_OFFSET_PTS);
}
// AVIOContext is opaque in this shim. FFmpeg's layout starts with
// `const AVClass *av_class; unsigned char *buffer;` so the caller-owned
// internal buffer lives at offset sizeof(void*). Needed because
// avio_context_free() does not release that buffer (FFmpeg 8.1 verified:
// leaving it leaks the probe-grown buffer, up to ~1MB, per open).
inline uint8_t** avio_buffer_slot(AVIOContext* c) {
    static_assert(sizeof(void*) == 8, "AVIOContext prefix assumes x64");
    return reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(c) + sizeof(void*));
}

inline AVBufferRef** codec_hw_frames_ctx_slot(AVCodecContext* c) {
    return reinterpret_cast<AVBufferRef**>(
        reinterpret_cast<uint8_t*>(c) + AVCODECCONTEXT_OFFSET_HW_FRAMES_CTX);
}
inline AVBufferRef* codec_hw_device_ctx(AVCodecContext* c) {
    return *reinterpret_cast<AVBufferRef**>(
        reinterpret_cast<uint8_t*>(c) + AVCODECCONTEXT_OFFSET_HW_DEVICE_CTX);
}
inline void codec_set_hw_device_ctx(AVCodecContext* c, AVBufferRef* d) {
    *reinterpret_cast<AVBufferRef**>(
        reinterpret_cast<uint8_t*>(c) + AVCODECCONTEXT_OFFSET_HW_DEVICE_CTX) = d;
}
using GetFormatFn = c_int (*)(AVCodecContext*, const c_int*);
inline void codec_set_get_format(AVCodecContext* c, GetFormatFn fn) {
    *reinterpret_cast<GetFormatFn*>(
        reinterpret_cast<uint8_t*>(c) + AVCODECCONTEXT_OFFSET_GET_FORMAT) = fn;
}
inline c_int codec_pix_fmt(const AVCodecContext* c) {
    return *reinterpret_cast<const c_int*>(
        reinterpret_cast<const uint8_t*>(c) + AVCODECCONTEXT_OFFSET_PIX_FMT);
}
