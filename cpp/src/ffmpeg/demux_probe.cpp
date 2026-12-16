// L0 demux probe: open a LOCAL file, find stream info, read one packet.
// Proves the runtime FFmpeg bindings actually work beyond version query.
// Usage: demux_probe.exe <path-to-local-video>
#include "ffmpeg/ffmpeg.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: demux_probe <video-file>\n"); return 2; }
    try {
        auto& ff = wdy::Ffmpeg::ensure_loaded();
        const auto& api = ff.api();
        const char* path = argv[1];

        AVFormatContext* ctx = nullptr;
        c_int rc = api.avformat_open_input(&ctx, path, nullptr, nullptr);
        if (rc < 0 || !ctx) {
            std::printf("open_input failed: %d (%s)\n", rc, ff.error_string(rc).c_str());
            return 1;
        }
        std::printf("open ok: %s\n", ctx->url ? ctx->url : "(no url)");

        rc = api.avformat_find_stream_info(ctx, nullptr);
        if (rc < 0) {
            std::printf("find_stream_info failed: %d (%s)\n", rc, ff.error_string(rc).c_str());
            api.avformat_close_input(&ctx);
            return 1;
        }
        std::printf("streams=%u duration=%lld us\n",
                    (unsigned)ctx->nb_streams, (long long)ctx->duration);

        // Find first video stream via the prefix fields we defined.
        int video_idx = -1;
        for (unsigned i = 0; i < ctx->nb_streams; ++i) {
            AVStream* s = ctx->streams[i];
            if (s->codecpar && s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                std::printf("stream[%u]: codec=%d %dx%d\n", i,
                            s->codecpar->codec_id, s->codecpar->width, s->codecpar->height);
                if (video_idx < 0) video_idx = (int)i;
            }
        }
        if (video_idx < 0) { std::printf("no video stream\n"); api.avformat_close_input(&ctx); return 1; }

        AVPacket* pkt = api.av_packet_alloc();
        if (!pkt) { std::printf("packet_alloc failed\n"); api.avformat_close_input(&ctx); return 1; }

        int packets = 0;
        for (int i = 0; i < 200; ++i) {
            rc = api.av_read_frame(ctx, pkt);
            if (rc < 0) break;
            if (pkt->stream_index == video_idx && ++packets == 1) {
                std::printf("first video packet: pts=%lld dts=%lld size=%d flags=%d\n",
                            (long long)pkt->pts, (long long)pkt->dts, pkt->size, pkt->flags);
            }
            api.av_packet_unref(pkt);
        }
        api.av_packet_free(&pkt);
        api.avformat_close_input(&ctx);

        std::printf("video packets read: %d\n", packets);
        std::printf("L0 DEMUX PROBE: %s\n", packets > 0 ? "PASS" : "FAIL");
        return packets > 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::printf("L0 DEMUX PROBE: FAIL - %s\n", e.what());
        return 1;
    }
}
