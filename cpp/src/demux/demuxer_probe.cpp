// L2a probe: exercise the C++ Demuxer wrapper (open/info/read/seek/cancel).
// No window, no decode -- demux only. Usage: demuxer_probe <local-video>
#include "demux/demux.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: demuxer_probe <video-file>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)

    try {
        auto d = wdy::Demuxer::open(argv[1]);
        const auto& info = d.info();
        std::printf("format=%s (%s)\n", info.format_name.c_str(), info.format_long_name.c_str());
        std::printf("duration=%.3fs streams=%zu video=%d audio=%d\n",
                    info.duration_seconds, info.streams.size(), info.video_stream, info.audio_stream);
        EXPECT(info.has_duration && info.duration_seconds > 0, "duration > 0");
        EXPECT(info.video_stream >= 0, "has video stream");
        const wdy::StreamInfo* v = info.video();
        EXPECT(v && v->width > 0 && v->height > 0, "video dimensions > 0");
        if (v) std::printf("video: %dx%d codec=%d (%s) fps_valid=%d\n",
                           v->width, v->height, v->codec_id, v->codec_name.c_str(), v->has_frame_rate);

        auto* pkt = d.api().av_packet_alloc();
        EXPECT(pkt != nullptr, "packet alloc");
        int n = 0;
        for (int i = 0; i < 500; ++i) {
            auto r = d.read_packet(pkt);
            if (r == wdy::PacketRead::Eof) break;
            if (r == wdy::PacketRead::Packet) ++n;
            d.api().av_packet_unref(pkt);
        }
        std::printf("packets read (all streams)=%d\n", n);
        EXPECT(n > 0, "read at least one packet");

        // Seek to 1s and read again.
        d.seek(1.0);
        int n2 = 0;
        for (int i = 0; i < 100; ++i) {
            auto r = d.read_packet(pkt);
            if (r == wdy::PacketRead::Eof) break;
            if (r == wdy::PacketRead::Packet) ++n2;
            d.api().av_packet_unref(pkt);
        }
        std::printf("packets after seek(1.0)=%d\n", n2);
        EXPECT(n2 > 0, "read packets after seek");

        d.api().av_packet_free(&pkt);
        std::printf("cancel handle set before cancel=%d\n", d.cancel_handle()->load());
        d.cancel();
        std::printf("cancel handle after cancel=%d\n", d.cancel_handle()->load());
        EXPECT(d.cancel_handle()->load() == 1, "cancel flag set");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what());
        ++fails;
    }

    std::printf("L2a DEMUXER PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
