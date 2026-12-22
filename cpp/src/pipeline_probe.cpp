// L2c pipeline probe: DemuxWorker -> DecodeWorker -> frame pop + seek + stop.
// Headless: two worker threads, no window, no present. Usage: pipeline_probe <video>
#include "demux/packet_queue.h"
#include "decode/decode_worker.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: pipeline_probe <video-file>\n"); return 2; }
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto demuxer = std::make_shared<wdy::Demuxer>(wdy::Demuxer::open(argv[1]));
        const wdy::StreamInfo* v = demuxer->info().video();
        EXPECT(v != nullptr, "video stream");
        int video_index = v ? v->index : -1;

        // Give demuxer ownership to the demux thread; build decoder on a new
        // D3D11 device from the same AVStream pointer (owned by demuxer, moved).
        // We must find the AVStream BEFORE moving the demuxer in.
        AVStream* avstream = nullptr;
        for (unsigned i = 0; i < demuxer->context()->nb_streams; ++i) {
            AVStream* s = demuxer->context()->streams[i];
            if (s && s->index == video_index) { avstream = s; break; }
        }
        EXPECT(avstream != nullptr, "raw AVStream");
        if (!avstream) { std::printf("PIPELINE PROBE: FAIL (no AVStream)\n"); return 1; }

        auto d3d11 = wdy::D3d11Context::create();
        auto decoder = wdy::D3d11vaDecoder::create(avstream, std::move(d3d11));
        auto dw = wdy::DemuxWorker::spawn(std::move(demuxer), 64*1024, 8*1024*1024);
        auto decw = wdy::DecodeWorker::spawn(std::move(decoder), 8);

        uint64_t generation = 0;
        int frames = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        // Pump: pop packets from demux worker, feed decode worker; pop frames.
        while (std::chrono::steady_clock::now() < deadline && frames < 10) {
            wdy::PacketItem item;
            if (dw.try_pop(item)) {
                if (item.stream_index() == video_index) {
                    if (!decw.try_send(item)) dw.requeue_front(std::move(item));
                }
                // non-video packet: item destructor frees it
            }
            wdy::DecodedFrame frame(nullptr, nullptr);
            if (decw.try_pop(generation, frame)) {
                if (frame.d3d11_texture().ptr) ++frames;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::printf("frames decoded via pipeline=%d\n", frames);
        EXPECT(frames > 0, "pipeline produced at least one D3D11 frame");

        // Seek to generation 1, verify frames of new generation arrive and no
        // stale (gen 0) frame leaks through.
        dw.seek(1.0, 1);
        decw.flush(1);
        generation = 1;
        int gen1_frames = 0;
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline && gen1_frames < 3) {
            wdy::PacketItem item;
            if (dw.try_pop(item)) {
                if (item.stream_index() == video_index) {
                    if (!decw.try_send(item)) dw.requeue_front(std::move(item));
                }
            }
            wdy::DecodedFrame frame(nullptr, nullptr);
            if (decw.try_pop(generation, frame)) {
                EXPECT(frame.d3d11_texture().ptr != nullptr, "gen1 frame has texture");
                ++gen1_frames;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::printf("frames after seek(gen1)=%d\n", gen1_frames);
        EXPECT(gen1_frames > 0, "pipeline resumes after seek (gen1 frames)");

        std::printf("demux error='%s' decode error='%s'\n", dw.error().c_str(), decw.error().c_str());
        EXPECT(dw.error().empty(), "no demux worker error");
        EXPECT(decw.error().empty(), "no decode worker error");
        decw.stop();
        dw.stop();
        std::printf("PIPELINE PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
        return fails == 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::printf("EXCEPTION: %s\n", e.what());
        std::printf("PIPELINE PROBE: FAIL (exception)\n");
        return 1;
    }
}
