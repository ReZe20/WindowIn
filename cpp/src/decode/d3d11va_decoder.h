// D3D11VA hardware decoding (C++ port of rust decode/mod.rs).
// Decode happens on one thread; all immediate/video context calls hold the
// D3d11Context gate. AVFrame.data[0]=ID3D11Texture2D, data[1]=array slice.
#pragma once

#include "decode/d3d11_context.h"
#include "ffmpeg/ffmpeg.h"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace wdy {

class DecoderError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// One decoded D3D11VA frame. RAII: unref+free on destruction.
class DecodedFrame {
public:
    DecodedFrame(AVFrame* f, const Ffmpeg* ff) : frame_(f), ffmpeg_(ff) {}
    ~DecodedFrame();
    DecodedFrame(DecodedFrame&& o) noexcept : frame_(o.frame_), ffmpeg_(o.ffmpeg_) { o.frame_ = nullptr; }
    DecodedFrame& operator=(DecodedFrame&& o) noexcept;
    DecodedFrame(const DecodedFrame&) = delete;
    DecodedFrame& operator=(const DecodedFrame&) = delete;

    int width() const { return frame_ ? frame_->width : 0; }
    int height() const { return frame_ ? frame_->height : 0; }
    int pixel_format() const { return frame_ ? frame_->format : 0; }
    std::string pixel_format_name() const;
    int64_t pts() const;
    // (texture, array slice). data[0] null => no texture.
    struct Texture { void* ptr; size_t slice; };
    Texture d3d11_texture() const;

private:
    AVFrame* frame_;
    const Ffmpeg* ffmpeg_;
};

// D3D11VA decoder for one video stream, bound to a D3d11Context (so decode
// textures live on the same device as the renderer/swap chain).
class D3d11vaDecoder {
public:
    // pool_override > 0 forces a fixed D3D11VA surface pool (standby preload
    // uses a tiny pool: it only decodes the first frame, then releases it).
    static D3d11vaDecoder create(AVStream* stream, std::unique_ptr<D3d11Context> ctx,
                                 int pool_override = 0);

    ~D3d11vaDecoder();
    D3d11vaDecoder(D3d11vaDecoder&&) noexcept;
    D3d11vaDecoder& operator=(D3d11vaDecoder&&) noexcept;
    D3d11vaDecoder(const D3d11vaDecoder&) = delete;
    D3d11vaDecoder& operator=(const D3d11vaDecoder&) = delete;

    void send_packet(const AVPacket* packet, bool discard_nonref = false);
    DecodedFrame receive_frame();   // throws FrameUnavailable on EAGAIN/EOF
    void flush();                    // send NULL to drain delayed frames
    void flush_buffers();            // reset after seek

    int coded_width() const { return coded_width_; }
    int coded_height() const { return coded_height_; }

    struct FrameUnavailable : std::runtime_error { using std::runtime_error::runtime_error; };

private:
    D3d11vaDecoder() = default;
    const Ffmpeg* ffmpeg_ = nullptr;
    std::unique_ptr<D3d11Context> d3d11_;
    AVBufferRef* hw_device_ = nullptr;
    AVCodecContext* codec_context_ = nullptr;
    int coded_width_ = 0, coded_height_ = 0;
    long long surface_bytes_ = 0;
    bool counted_ = false;

    void release();
};

} // namespace wdy
