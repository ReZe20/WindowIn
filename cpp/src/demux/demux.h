// libavformat demuxing (C++ port of rust demux/mod.rs, minus range_cache/queue).
#pragma once

#include "ffmpeg/ffmpeg.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace wdy {

class RangeReader;

enum class MediaType { Video, Audio, Subtitle, Data, Attachment, Other };
inline const char* media_type_label(MediaType t) {
    switch (t) {
        case MediaType::Video: return "video";
        case MediaType::Audio: return "audio";
        case MediaType::Subtitle: return "subtitle";
        case MediaType::Data: return "data";
        case MediaType::Attachment: return "attachment";
        default: return "other";
    }
}

struct StreamInfo {
    int index = 0;
    MediaType media_type = MediaType::Other;
    int codec_id = 0;
    std::string codec_name;
    uint32_t width = 0, height = 0, sample_rate = 0, channels = 0;
    int format = 0, profile = 0, level = 0;
    int64_t bit_rate = 0;
    AVRational time_base{};
    bool has_duration = false;
    double duration_seconds = 0.0;
    bool has_frame_rate = false;
    AVRational frame_rate{};
};

struct MediaInfo {
    double network_open_ms = 0.0;
    std::string path;
    std::string format_name, format_long_name;
    bool has_duration = false;
    double duration_seconds = 0.0;
    std::vector<StreamInfo> streams;
    int video_stream = -1; // index into streams
    int audio_stream = -1;
    const StreamInfo* video() const {
        return video_stream >= 0 && video_stream < (int)streams.size() ? &streams[video_stream] : nullptr;
    }
    const StreamInfo* audio() const {
        return audio_stream >= 0 && audio_stream < (int)streams.size() ? &streams[audio_stream] : nullptr;
    }
};

enum class PacketRead { Packet, Eof, Again };

using HeaderList = std::vector<std::pair<std::string, std::string>>;

// Owns one AVFormatContext (and optionally a network AVIOContext).
// Not thread-safe: owned and used by exactly one thread at a time.
class Demuxer {
public:
    static Demuxer open(const std::string& path);
    static Demuxer open_with_headers(const std::string& path, const HeaderList& headers);

    ~Demuxer();
    Demuxer(Demuxer&& other) noexcept;
    Demuxer& operator=(Demuxer&& other) noexcept;
    Demuxer(const Demuxer&) = delete;
    Demuxer& operator=(const Demuxer&) = delete;

    const MediaInfo& info() const { return info_; }
    MediaInfo& info() { return info_; }
    bool is_network() const { return is_network_; }
    void cancel() { cancel_->store(true); }
    std::shared_ptr<std::atomic<bool>> cancel_handle() const { return cancel_; }

    void seek(double seconds);
    // Network sources: reopen before seek (custom AVIO byte-range state gets
    // stale on backward seek); local files do a cheap in-place seek.
    void reopen_at(double seconds);

    // Read one packet into a caller-owned AVPacket (av_packet_alloc'd).
    PacketRead read_packet(AVPacket* packet);

    AVFormatContext* context() const { return context_; }
    const FfmpegApi& api() const { return ffmpeg_->api(); }

private:
    Demuxer() = default;
    static Demuxer open_impl(const std::string& path, const HeaderList& headers,
                             std::shared_ptr<std::atomic<bool>> shared_cancel = nullptr);
    void release();
    void build_info();
    static StreamInfo stream_info(AVStream* stream, AVCodec* dummy = nullptr);

    AVFormatContext* context_ = nullptr;
    AVIOContext* io_ = nullptr;
    // Range read-through cache: io_ may point at a custom AVIOContext whose
    // callbacks drive RangeReader, while network_io_ keeps the real connection.
    AVIOContext* range_avio_ = nullptr;
    RangeReader* range_reader_ = nullptr;
    AVIOContext* network_io_ = nullptr;
    bool is_network_ = false;
    std::string path_;
    HeaderList headers_;
    MediaInfo info_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    std::unique_ptr<AVIOInterruptCB> interrupt_;
    const Ffmpeg* ffmpeg_ = nullptr;
};

} // namespace wdy
