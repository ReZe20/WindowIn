// Review-fix probe: a SOFTWARE-decoded frame must NOT be reported as a D3D11
// texture. FFV1/yuv420p has non-null data[0] (CPU pixels) but no COM texture.
// Usage: soft_frame_probe <ffv1-video>
#include "decode/d3d11va_decoder.h"
#include "demux/demux.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: soft_frame_probe <video>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto demux = wdy::Demuxer::open(argv[1]);
        const wdy::StreamInfo* v = demux.info().video();
        EXPECT(v != nullptr, "has video stream");
        AVStream* avs = nullptr;
        for (unsigned i = 0; i < demux.context()->nb_streams; ++i) {
            AVStream* s = demux.context()->streams[i];
            if (s && s->index == v->index) { avs = s; break; }
        }
        EXPECT(avs != nullptr, "raw AVStream");
        auto d3d11 = wdy::D3d11Context::create();
        auto dec = wdy::D3d11vaDecoder::create(avs, std::move(d3d11));
        auto* pkt = demux.api().av_packet_alloc();
        int got = 0, falsely_tagged = 0;
        for (int i = 0; i < 100 && got < 3; ++i) {
            auto r = demux.read_packet(pkt);
            if (r == wdy::PacketRead::Eof) break;
            if (r != wdy::PacketRead::Packet || pkt->stream_index != v->index) {
                demux.api().av_packet_unref(pkt); continue;
            }
            try {
                dec.send_packet(pkt);
                demux.api().av_packet_unref(pkt);
                for (;;) {
                    try {
                        auto f = dec.receive_frame();
                        ++got;
                        std::printf("frame fmt='%s' (pix_fmt=%d) d3d11_texture=%p\n",
                                    f.pixel_format_name().c_str(),
                                    f.pixel_format(),
                                    (void*)f.d3d11_texture().ptr);
                        if (f.d3d11_texture().ptr) ++falsely_tagged;
                    } catch (const wdy::D3d11vaDecoder::FrameUnavailable&) { break; }
                }
            } catch (...) { demux.api().av_packet_unref(pkt); }
        }
        demux.api().av_packet_free(&pkt);
        std::printf("soft frames=%d falsely tagged as D3D11=%d\n", got, falsely_tagged);
        EXPECT(got > 0, "decoded at least one software frame");
        EXPECT(falsely_tagged == 0, "software frames must NOT be reported as D3D11 textures");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    std::printf("SOFT FRAME PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
