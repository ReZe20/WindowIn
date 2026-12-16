// L4a probe: open a local AV file, find the audio stream, decode audio
// packets through AudioDecoder+AAC+swresample, assert PCM comes out.
// Headless (no audio device). Usage: audio_probe <video-with-audio>
#include "audio/audio_decoder.h"
#include "demux/demux.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: audio_probe <video-with-audio>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto demux = wdy::Demuxer::open(argv[1]);
        const wdy::StreamInfo* a = demux.info().audio();
        EXPECT(a != nullptr, "has audio stream");
        if (!a) { std::printf("AUDIO PROBE: FAIL (no audio)\n"); return 1; }
        std::printf("audio: codec=%d rate=%u ch=%u name=%s\n", a->codec_id,
                    a->sample_rate, a->channels, a->codec_name.c_str());

        AVStream* avs = nullptr;
        for (unsigned i = 0; i < demux.context()->nb_streams; ++i) {
            AVStream* s = demux.context()->streams[i];
            if (s && s->index == a->index) { avs = s; break; }
        }
        EXPECT(avs != nullptr, "raw audio AVStream");
        auto decoder = wdy::AudioDecoder::create(avs);
        std::printf("decoder out: %uHz %uch\n", decoder.output_rate(), decoder.output_channels());
        EXPECT(decoder.output_rate() == 48000 && decoder.output_channels() == 2, "output 48k stereo");

        auto* pkt = demux.api().av_packet_alloc();
        size_t total_samples = 0;
        int packets = 0;
        for (int i = 0; i < 300; ++i) {
            auto r = demux.read_packet(pkt);
            if (r == wdy::PacketRead::Eof) break;
            if (r != wdy::PacketRead::Packet || pkt->stream_index != a->index) {
                demux.api().av_packet_unref(pkt); continue;
            }
            try {
                auto pcm = decoder.decode_packet(pkt);
                total_samples += pcm.size();
                ++packets;
            } catch (const std::exception& e) {
                std::printf("decode err: %s\n", e.what());
            }
            demux.api().av_packet_unref(pkt);
            if (total_samples > 48000 * 2) break; // ~1s of stereo f32
        }
        auto tail = decoder.flush();
        total_samples += tail.size();
        demux.api().av_packet_free(&pkt);
        std::printf("audio packets=%zu total f32 samples=%zu (~%.2fs)\n",
                    (size_t)packets, total_samples,
                    (double)total_samples / decoder.output_channels() / decoder.output_rate());
        EXPECT(packets > 0, "decoded at least one audio packet");
        EXPECT(total_samples > 0, "produced PCM samples");
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    std::printf("L4a AUDIO PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
