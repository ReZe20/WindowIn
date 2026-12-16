// FFmpeg audio decoder implementation. Keep comments ASCII.
#include "audio/audio_decoder.h"

namespace wdy {

AudioDecoder AudioDecoder::create(AVStream* stream, uint32_t output_rate, uint32_t output_channels) {
    if (!stream) throw AudioError("null audio AVStream");
    AVCodecParameters* cp = stream->codecpar;
    if (!cp) throw AudioError("audio stream has no AVCodecParameters");

    const Ffmpeg& ff = Ffmpeg::ensure_loaded();
    const FfmpegApi& api = ff.api();
    const AVCodec* decoder = api.avcodec_find_decoder(cp->codec_id);
    if (!decoder) throw AudioError("no decoder for audio codec id " + std::to_string(cp->codec_id));

    AVCodecContext* ctx = api.avcodec_alloc_context3(decoder);
    if (!ctx) throw AudioError("avcodec_alloc_context3(audio) returned null");
    int code = api.avcodec_parameters_to_context(ctx, cp);
    if (code < 0) { api.avcodec_free_context(&ctx); throw AudioError("audio parameters_to_context: " + ff.error_string(code)); }
    code = api.avcodec_open2(ctx, decoder, nullptr);
    if (code < 0) { api.avcodec_free_context(&ctx); throw AudioError("audio avcodec_open2: " + ff.error_string(code)); }

    // Input layout: from codecpar; default if unspecified.
    AVChannelLayout in_layout = cp->ch_layout;
    if (in_layout.nb_channels <= 0) api.av_channel_layout_default(&in_layout, (int)output_channels);
    int in_format = cp->format >= 0 ? cp->format : 8; // FLTP fallback
    int in_rate = cp->sample_rate;

    AVChannelLayout out_layout{};
    api.av_channel_layout_default(&out_layout, (int)output_channels);

    SwrContext* swr = nullptr;
    code = api.swr_alloc_set_opts2(&swr, &out_layout, 3 /*FLT*/, (int)output_rate,
                                   &in_layout, in_format, in_rate, 0, nullptr);
    if (code < 0 || !swr) { api.avcodec_free_context(&ctx); throw AudioError("swr_alloc_set_opts2: " + ff.error_string(code)); }
    code = api.swr_init(swr);
    if (code < 0) { api.swr_free(&swr); api.avcodec_free_context(&ctx); throw AudioError("swr_init: " + ff.error_string(code)); }

    AudioDecoder out;
    out.ffmpeg_ = &ff;
    out.codec_context_ = ctx;
    out.swr_ = swr;
    out.output_rate_ = output_rate;
    out.output_channels_ = output_channels;
    return out;
}

std::vector<float> AudioDecoder::decode_packet(const AVPacket* packet) {
    int code = ffmpeg_->api().avcodec_send_packet(codec_context_, packet);
    if (code < 0) throw AudioError("audio send_packet: " + ffmpeg_->error_string(code));
    return drain_frames();
}
std::vector<float> AudioDecoder::flush() {
    int code = ffmpeg_->api().avcodec_send_packet(codec_context_, nullptr);
    if (code < 0 && code != AVERROR_EOF) throw AudioError("audio send_packet(NULL): " + ffmpeg_->error_string(code));
    return drain_frames();
}
void AudioDecoder::flush_buffers() { ffmpeg_->api().avcodec_flush_buffers(codec_context_); }

std::vector<float> AudioDecoder::drain_frames() {
    const FfmpegApi& api = ffmpeg_->api();
    std::vector<float> out;
    for (;;) {
        AVFrame* frame = api.av_frame_alloc();
        if (!frame) throw AudioError("av_frame_alloc(audio) null");
        int code = api.avcodec_receive_frame(codec_context_, frame);
        if (code == AVERROR_EAGAIN || code == AVERROR_EOF) { api.av_frame_free(&frame); break; }
        if (code < 0) { api.av_frame_free(&frame); throw AudioError("audio receive_frame: " + ffmpeg_->error_string(code)); }
        auto samples = resample_frame(frame);
        out.insert(out.end(), samples.begin(), samples.end());
        api.av_frame_unref(frame);
        api.av_frame_free(&frame);
    }
    return out;
}

std::vector<float> AudioDecoder::resample_frame(AVFrame* frame) {
    const FfmpegApi& api = ffmpeg_->api();
    int in_samples = frame->nb_samples;
    if (in_samples <= 0) return {};
    int capacity = api.swr_get_out_samples(swr_, in_samples);
    if (capacity <= 0) capacity = in_samples * 2 + 1024;
    std::vector<float> output((size_t)capacity * output_channels_);
    uint8_t* out_ptr = reinterpret_cast<uint8_t*>(output.data());
    uint8_t** out_ptrs = &out_ptr;
    const uint8_t* const* in_ptrs = frame->extended_data
        ? reinterpret_cast<const uint8_t* const*>(frame->extended_data)
        : reinterpret_cast<const uint8_t* const*>(frame->data);
    int converted = api.swr_convert(swr_, out_ptrs, capacity, in_ptrs, in_samples);
    if (converted < 0) throw AudioError("swr_convert: " + ffmpeg_->error_string(converted));
    output.resize((size_t)converted * output_channels_);
    return output;
}

void AudioDecoder::release() {
    if (swr_) { ffmpeg_->api().swr_free(&swr_); swr_ = nullptr; }
    if (codec_context_) { ffmpeg_->api().avcodec_free_context(&codec_context_); codec_context_ = nullptr; }
    ffmpeg_ = nullptr;
}
AudioDecoder::~AudioDecoder() { release(); }
AudioDecoder::AudioDecoder(AudioDecoder&& o) noexcept
    : ffmpeg_(o.ffmpeg_), codec_context_(o.codec_context_), swr_(o.swr_),
      output_rate_(o.output_rate_), output_channels_(o.output_channels_) {
    o.codec_context_ = nullptr; o.swr_ = nullptr; o.ffmpeg_ = nullptr;
}
AudioDecoder& AudioDecoder::operator=(AudioDecoder&& o) noexcept {
    if (this != &o) {
        release();
        ffmpeg_ = o.ffmpeg_; codec_context_ = o.codec_context_; swr_ = o.swr_;
        output_rate_ = o.output_rate_; output_channels_ = o.output_channels_;
        o.codec_context_ = nullptr; o.swr_ = nullptr; o.ffmpeg_ = nullptr;
    }
    return *this;
}

} // namespace wdy
