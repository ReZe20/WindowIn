// L2b decode probe: demux -> D3D11VA decode -> assert first frame has a texture.
// Headless: no window, no present, no audio. Usage: decode_probe <video-file>
#include "decode/d3d11va_decoder.h"
#include "demux/demux.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: decode_probe <video-file>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto demux = wdy::Demuxer::open(argv[1]);
        const wdy::StreamInfo* v = demux.info().video();
        EXPECT(v != nullptr, "has video stream");
        if (!v) { std::printf("L2b DECODE PROBE: FAIL (no video)\n"); return 1; }

        // Find the raw AVStream for the video (decoder needs its AVCodecParameters).
        AVStream* avstream = nullptr;
        for (unsigned i = 0; i < demux.context()->nb_streams; ++i) {
            AVStream* s = demux.context()->streams[i];
            if (s && s->index == v->index) { avstream = s; break; }
        }
        EXPECT(avstream != nullptr, "raw AVStream found");
        if (!avstream) { std::printf("L2b DECODE PROBE: FAIL (no AVStream)\n"); return 1; }

        auto d3d11 = wdy::D3d11Context::create();
        auto decoder = wdy::D3d11vaDecoder::create(avstream, std::move(d3d11));
        std::printf("decoder opened: codec=%d coded=%dx%d\n", v->codec_id,
                    decoder.coded_width(), decoder.coded_height());

        auto* pkt = demux.api().av_packet_alloc();
        int sent = 0, got = 0;
        bool have_texture = false;
        wdy::DecodedFrame::Texture tex{nullptr, 0};
        for (int i = 0; i < 300 && !have_texture; ++i) {
            auto r = demux.read_packet(pkt);
            if (r == wdy::PacketRead::Eof) break;
            if (r != wdy::PacketRead::Packet) continue;
            if (pkt->stream_index != v->index) { demux.api().av_packet_unref(pkt); continue; }
            try { decoder.send_packet(pkt); ++sent; }
            catch (const wdy::DecoderError& e) {
                std::printf("send_packet err: %s\n", e.what());
                demux.api().av_packet_unref(pkt);
                continue;
            }
            demux.api().av_packet_unref(pkt);
            // Drain frames after each packet.
            for (;;) {
                try {
                    auto frame = decoder.receive_frame();
                    ++got;
                    if (!have_texture) {
                        tex = frame.d3d11_texture();
                        if (tex.ptr) {
                            have_texture = true;
                            std::printf("frame: %dx%d fmt=%s pts=%lld texture=%p slice=%zu\n",
                                        frame.width(), frame.height(), frame.pixel_format_name().c_str(),
                                        (long long)frame.pts(), tex.ptr, tex.slice);
                        }
                    }
                } catch (const wdy::D3d11vaDecoder::FrameUnavailable&) { break; }
                  catch (const wdy::DecoderError& e) { std::printf("recv err: %s\n", e.what()); break; }
            }
        }
        demux.api().av_packet_free(&pkt);
        std::printf("packets sent=%d frames received=%d\n", sent, got);
        EXPECT(sent > 0, "sent at least one packet");
        EXPECT(got > 0, "decoded at least one frame");
        EXPECT(have_texture && tex.ptr != nullptr, "frame carries a D3D11 texture");
        EXPECT(decoder.coded_width() > 0 && decoder.coded_height() > 0, "coded dimensions > 0");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what());
        ++fails;
    }
    std::printf("L2b DECODE PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
