// Runtime-loaded FFmpeg 8 bindings (C++ port of rust ffmpeg/mod.rs).
// Loads the four DLLs the app ships as data; no build-time linking, so the
// MinGW-built FFmpeg DLLs and clang-cl-built player never share a CRT.
#pragma once

#include "ffmpeg_types.h"

#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace wdy {

class FfmpegError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Versions {
    unsigned avformat, avcodec, avutil;
};

// Function-pointer table. Each symbol is resolved from a fixed DLL, matching
// the Rust `symbol!(library, ...)` bindings exactly.
struct FfmpegApi {
    // libavutil
    c_uint (*avutil_version)();
    const char* (*av_version_info)();
    c_int (*av_strerror)(c_int, char*, size_t);
    c_int (*av_opt_set_int)(void*, const char*, int64_t, c_int);
    AVFrame* (*av_frame_alloc)();
    void (*av_frame_free)(AVFrame**);
    void (*av_frame_unref)(AVFrame*);
    AVBufferRef* (*av_buffer_ref)(const AVBufferRef*);
    void (*av_buffer_unref)(AVBufferRef**);
    c_int (*av_dict_set)(AVDictionary**, const char*, const char*, c_int);
    void (*av_dict_free)(AVDictionary**);
    c_int (*av_hwdevice_ctx_create)(AVBufferRef**, c_int, const char*, void*, c_int);
    AVBufferRef* (*av_hwdevice_ctx_alloc)(c_int);
    c_int (*av_hwdevice_ctx_init)(AVBufferRef*);
    c_int (*av_hwframe_ctx_init)(AVBufferRef*);
    c_int (*av_hwframe_transfer_data)(AVFrame*, const AVFrame*, c_int);
    const char* (*av_get_pix_fmt_name)(c_int);
    c_int (*av_get_pix_fmt)(const char*);
    void (*av_channel_layout_default)(AVChannelLayout*, c_int);

    // libswresample
    c_int (*swr_alloc_set_opts2)(SwrContext**, const AVChannelLayout*, c_int, c_int,
                                 const AVChannelLayout*, c_int, c_int, c_int, void*);
    c_int (*swr_init)(SwrContext*);
    c_int (*swr_convert)(SwrContext*, uint8_t**, c_int, const uint8_t* const*, c_int);
    c_int (*swr_get_out_samples)(SwrContext*, c_int);
    void (*swr_free)(SwrContext**);

    // libavformat
    c_uint (*avformat_version)();
    AVFormatContext* (*avformat_alloc_context)();
    void (*avformat_free_context)(AVFormatContext*);
    c_int (*avio_open2)(AVIOContext**, const char*, c_int, const AVIOInterruptCB*, AVDictionary**);
    void (*avio_context_free)(AVIOContext**);
    c_int (*avio_closep)(AVIOContext**);  // closes underlying URL connection too
    AVIOContext* (*avio_alloc_context)(uint8_t*, c_int, c_int, void*,
        c_int (*)(void*, uint8_t*, c_int),
        c_int (*)(void*, const uint8_t*, c_int),
        int64_t (*)(void*, int64_t, c_int));
    c_int (*avio_read)(AVIOContext*, uint8_t*, c_int);
    int64_t (*avio_seek)(AVIOContext*, int64_t, c_int);
    int64_t (*avio_size)(AVIOContext*);
    void* (*av_malloc)(size_t);
    void (*av_free)(void*);
    c_int (*avformat_open_input)(AVFormatContext**, const char*, const void*, AVDictionary**);
    c_int (*avformat_find_stream_info)(AVFormatContext*, void*);
    void (*avformat_close_input)(AVFormatContext**);
    c_int (*avformat_network_init)();
    c_int (*av_find_best_stream)(AVFormatContext*, c_int, c_int, c_int, void*, c_int);
    c_int (*av_read_frame)(AVFormatContext*, AVPacket*);
    c_int (*avformat_seek_file)(AVFormatContext*, c_int, int64_t, int64_t, int64_t, c_int);
    c_int (*avformat_flush)(AVFormatContext*);   // FFmpeg 8.1 returns int, not void
    AVRational (*av_guess_frame_rate)(AVFormatContext*, AVStream*, AVFrame*);

    // libavcodec
    c_uint (*avcodec_version)();
    const AVCodec* (*avcodec_find_decoder)(c_int);
    AVCodecContext* (*avcodec_alloc_context3)(const AVCodec*);
    void (*avcodec_free_context)(AVCodecContext**);
    c_int (*avcodec_parameters_to_context)(AVCodecContext*, const AVCodecParameters*);
    c_int (*avcodec_open2)(AVCodecContext*, const AVCodec*, void*);
    c_int (*avcodec_default_get_format)(AVCodecContext*, const c_int*);
    c_int (*avcodec_get_hw_frames_parameters)(AVCodecContext*, AVBufferRef*, c_int, AVBufferRef**);
    c_int (*avcodec_send_packet)(AVCodecContext*, const AVPacket*);
    c_int (*avcodec_receive_frame)(AVCodecContext*, AVFrame*);
    void (*avcodec_flush_buffers)(AVCodecContext*);
    const char* (*avcodec_get_name)(c_int);
    AVPacket* (*av_packet_alloc)();
    void (*av_packet_free)(AVPacket**);
    void (*av_packet_unref)(AVPacket*);
    AVPacket* (*av_packet_clone)(const AVPacket*);
};

// Owns the four loaded DLLs and the resolved function table. Process-wide
// singleton, like the Rust OnceLock<Ffmpeg>.
class Ffmpeg {
public:
    static Ffmpeg& ensure_loaded();

    const FfmpegApi& api() const { return api_; }
    Versions versions() const;
    c_int check(const char* operation, c_int code) const;
    std::string error_string(c_int code) const;
    const std::string& directory() const { return directory_; }

    Ffmpeg(const Ffmpeg&) = delete;
    Ffmpeg& operator=(const Ffmpeg&) = delete;

private:
    Ffmpeg() = default;
    void load();

    // Library handles are deliberately leaked (no destructor): freeing them in
    // a static destructor would run FreeLibrary during DllMain detach.
    struct Library {
        void* handle = nullptr;
        void* symbol(const char* name, const char* lib_name) const;
    };

    Library avutil_, avcodec_, avformat_, swresample_;
    FfmpegApi api_{};
    std::string directory_;

    static std::wstring discover_directory();
};

} // namespace wdy
