#define NOMINMAX
// Pipeline cycle probe: Demuxer/DemuxWorker + D3d11vaDecoder/DecodeWorker
// repeated open/pump/stop cycles vs private bytes and handles (no renderer,
// no audio, no swapchain). Isolates the native decode path.
// usage: pipeline_leak_probe <url> [cycles=15] [mode=full|demux]
#include "demux/packet_queue.h"
#include "decode/decode_worker.h"
#include "decode/d3d11_context.h"
#include "cache/block_store.h"

#include <windows.h>
#include <psapi.h>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

static long long private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return (long long)pmc.PrivateUsage;
    return 0;
}
static DWORD handle_count() { DWORD n = 0; GetProcessHandleCount(GetCurrentProcess(), &n); return n; }

static void dump_buckets(int cycle) {
    MEMORY_BASIC_INFORMATION mbi{};
    const unsigned char* addr = nullptr;
    long long b[4] = {0, 0, 0, 0};
    int n[4] = {0, 0, 0, 0};
    std::vector<long long> big;
    while (VirtualQuery(addr, &mbi, sizeof(mbi))) {
        const unsigned char* next = (const unsigned char*)mbi.BaseAddress + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE) {
            long long sz = (long long)mbi.RegionSize;
            int k = sz < 64 * 1024 ? 0 : sz < 1024 * 1024 ? 1 : sz < 8LL * 1024 * 1024 ? 2 : 3;
            b[k] += sz; n[k]++;
            if (k == 3) big.push_back(sz);
        }
        if (next <= addr) break;
        addr = next;
    }
    std::sort(big.begin(), big.end(), std::greater<long long>());
    std::printf("bucket %3d: <64K %lldMB/%d 64K~1M %lldMB/%d 1~8M %lldMB/%d >=8M %lldMB/%d top=[",
        cycle, b[0] / (1024 * 1024), n[0], b[1] / (1024 * 1024), n[1],
        b[2] / (1024 * 1024), n[2], b[3] / (1024 * 1024), n[3]);
    for (size_t i = 0; i < big.size() && i < 6; ++i)
        std::printf("%s%.1f", i ? "/" : "", (double)big[i] / (1024 * 1024));
    std::printf("]\n");
    std::fflush(stdout);
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: pipeline_leak_probe <url> [cycles] [full|demux|store]\n"); return 2; }
    const char* url = argv[1];
    int cycles = argc > 2 ? std::atoi(argv[2]) : 15;
    bool store_mode = argc > 3 && std::strcmp(argv[3], "store") == 0;
    bool decoder_mode = argc > 3 && std::strcmp(argv[3], "decoder") == 0;
    bool worker_mode = argc > 3 && std::strcmp(argv[3], "worker") == 0;
    bool full = !(argc > 3 && (std::strcmp(argv[3], "demux") == 0 || store_mode || decoder_mode || worker_mode));
    if (store_mode) {
        // BlockStore::get loop: one block put once, then N gets per cycle.
        wdy::BlockStore* store = wdy::BlockStore::shared();
        wdy::CacheKey key{"probe-video", "url", "play_probe-video"};
        std::vector<uint8_t> block(1024 * 1024, 0x5A);
        if (store) store->put(key, block.size(), 0, block.data(), block.size(), wdy::EntryHint{1, false});
        std::printf("cycles=%d mode=store\n", cycles);
        for (int i = 0; i <= cycles; ++i) {
            if (i < cycles && store) {
                std::vector<uint8_t> out;
                for (int k = 0; k < 20; ++k) store->get(key, 0, out);
            }
            std::printf("cycle %3d: priv=%lldMB handles=%lu\n", i, private_bytes() / (1024 * 1024), (unsigned long)handle_count());
            std::fflush(stdout);
        }
        return 0;
    }
    if (decoder_mode) {
        // Decoder-only loop: demux open (needed for AVStream) then create and
        // destroy the D3D11VA decoder without decode/demux worker threads.
        std::printf("cycles=%d mode=decoder\n", cycles);
        for (int i = 0; i <= cycles; ++i) {
            if (i < cycles) {
                try {
                    auto demuxer = wdy::Demuxer::open(url);
                    const wdy::StreamInfo* v = demuxer.info().video();
                    AVStream* avstream = nullptr;
                    for (unsigned s = 0; s < demuxer.context()->nb_streams; ++s) {
                        AVStream* st = demuxer.context()->streams[s];
                        if (st && v && st->index == v->index) { avstream = st; break; }
                    }
                    if (avstream) {
                        auto d3d11 = wdy::D3d11Context::create();
                        auto decoder = wdy::D3d11vaDecoder::create(avstream, std::move(d3d11));
                        if (std::getenv("WDY_PROBE_DECODE")) {
                            const wdy::FfmpegApi& api = wdy::Ffmpeg::ensure_loaded().api();
                            int frames = 0;
                            for (int k = 0; k < 400 && frames < 5; ++k) {
                                AVPacket* pkt = api.av_packet_alloc();
                                auto r = demuxer.read_packet(pkt);
                                if (r != wdy::PacketRead::Packet) { api.av_packet_free(&pkt); if (r == wdy::PacketRead::Eof) break; continue; }
                                if (pkt->stream_index == avstream->index) {
                                    decoder.send_packet(pkt);
                                    api.av_packet_free(&pkt);
                                    try {
                                        for (;;) {
                                            auto frame = decoder.receive_frame();
                                            if (frame.d3d11_texture().ptr) ++frames;
                                        }
                                    } catch (const wdy::D3d11vaDecoder::FrameUnavailable&) {}
                                } else {
                                    api.av_packet_free(&pkt);
                                }
                            }
                            if (std::getenv("WDY_PROBE_PRINT_FRAMES"))
                                std::printf("cycle %d decoded_frames=%d\n", i, frames);
                        }
                    }
                } catch (const std::exception& e) {
                    std::printf("cycle %d exception: %s\n", i, e.what());
                    return 1;
                }
            }
            std::printf("cycle %3d: priv=%lldMB handles=%lu\n", i, private_bytes() / (1024 * 1024), (unsigned long)handle_count());
            std::fflush(stdout);
        }
        return 0;
    }
    if (worker_mode) {
        // DecodeWorker-only loop: decoder + worker thread, no packets, no demux worker.
        std::printf("cycles=%d mode=worker\n", cycles);
        for (int i = 0; i <= cycles; ++i) {
            if (i < cycles) {
                try {
                    auto demuxer = wdy::Demuxer::open(url);
                    const wdy::StreamInfo* v = demuxer.info().video();
                    AVStream* avstream = nullptr;
                    for (unsigned s = 0; s < demuxer.context()->nb_streams; ++s) {
                        AVStream* st = demuxer.context()->streams[s];
                        if (st && v && st->index == v->index) { avstream = st; break; }
                    }
                    if (avstream) {
                        auto d3d11 = wdy::D3d11Context::create();
                        auto decoder = wdy::D3d11vaDecoder::create(avstream, std::move(d3d11));
                        auto w = wdy::DecodeWorker::spawn(std::move(decoder), 8);
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                        w.stop();
                    }
                } catch (const std::exception& e) {
                    std::printf("cycle %d exception: %s\n", i, e.what());
                    return 1;
                }
            }
            std::printf("cycle %3d: priv=%lldMB handles=%lu\n", i, private_bytes() / (1024 * 1024), (unsigned long)handle_count());
            std::fflush(stdout);
        }
        return 0;
    }
    std::printf("cycles=%d mode=%s\n", cycles, full ? "full" : "demux");
    for (int i = 0; i <= cycles; ++i) {
        if (i < cycles) {
            try {
                auto demuxer = std::make_shared<wdy::Demuxer>(wdy::Demuxer::open(url));
                const wdy::StreamInfo* v = demuxer->info().video();
                int video_index = v ? v->index : -1;
                AVStream* avstream = nullptr;
                for (unsigned s = 0; s < demuxer->context()->nb_streams; ++s) {
                    AVStream* st = demuxer->context()->streams[s];
                    if (st && st->index == video_index) { avstream = st; break; }
                }
                if (full && !avstream) { std::printf("no video stream\n"); return 1; }
                std::unique_ptr<wdy::DecodeWorker> decw;
                if (full) {
                    auto d3d11 = wdy::D3d11Context::create();
                    auto decoder = wdy::D3d11vaDecoder::create(avstream, std::move(d3d11));
                    decw = std::make_unique<wdy::DecodeWorker>(wdy::DecodeWorker::spawn(std::move(decoder), 8));
                }
                auto dw = wdy::DemuxWorker::spawn(std::move(demuxer), 64 * 1024, 8 * 1024 * 1024);
                // Pump up to ~6 video frames (or 600ms).
                int frames = 0;
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
                while (std::chrono::steady_clock::now() < deadline && frames < 6) {
                    wdy::PacketItem item;
                    if (dw.try_pop(item)) {
                        if (full && item.stream_index() == video_index) {
                            if (!decw->try_send(item)) dw.requeue_front(std::move(item));
                        }
                    }
                    if (decw) {
                        wdy::DecodedFrame frame(nullptr, nullptr);
                        if (decw->try_pop(0, frame) && frame.d3d11_texture().ptr) ++frames;
                    } else {
                        ++frames; // demux-only mode: count packets loosely
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (decw) decw->stop();
                dw.stop();
                if (decw) { decw.reset(); }
            } catch (const std::exception& e) {
                std::printf("cycle %d exception: %s\n", i, e.what());
                return 1;
            }
        }
        std::printf("cycle %3d: priv=%lldMB handles=%lu\n", i, private_bytes() / (1024 * 1024), (unsigned long)handle_count());
        std::fflush(stdout);
        if (i % 10 == 0) dump_buckets(i);
    }
    return 0;
}
