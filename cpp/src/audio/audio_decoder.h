// FFmpeg audio decoder + swresample (C++ port of rust audio/mod.rs).
// Decodes compressed audio -> interleaved f32 at a fixed output rate/channels.
#pragma once

#include "ffmpeg/ffmpeg.h"

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace wdy {

class AudioError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

constexpr uint32_t DEFAULT_OUTPUT_RATE = 48000;
constexpr uint32_t DEFAULT_OUTPUT_CHANNELS = 2;

class AudioDecoder {
public:
    // `stream` = live AVStream from an open AVFormatContext (outlives decoder).
    static AudioDecoder create(AVStream* stream,
                               uint32_t output_rate = DEFAULT_OUTPUT_RATE,
                               uint32_t output_channels = DEFAULT_OUTPUT_CHANNELS);
    ~AudioDecoder();
    AudioDecoder(AudioDecoder&&) noexcept;
    AudioDecoder& operator=(AudioDecoder&&) noexcept;
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    // Sends one packet, returns all resampled interleaved f32 samples.
    std::vector<float> decode_packet(const AVPacket* packet);
    std::vector<float> flush();        // drain delayed frames
    void flush_buffers();              // reset after seek
    uint32_t output_rate() const { return output_rate_; }
    uint32_t output_channels() const { return output_channels_; }

private:
    AudioDecoder() = default;
    std::vector<float> drain_frames();
    std::vector<float> resample_frame(AVFrame* frame);
    void release();

    const Ffmpeg* ffmpeg_ = nullptr;
    AVCodecContext* codec_context_ = nullptr;
    SwrContext* swr_ = nullptr;
    uint32_t output_rate_ = 0, output_channels_ = 0;
};

} // namespace wdy
