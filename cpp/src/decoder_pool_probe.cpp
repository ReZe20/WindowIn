#define NOMINMAX
// Isolate: does releasing D3d11vaDecoder return its 4K surface pool after Trim?
// usage: decoder_pool_probe <local-file> [w] [h]
#include "decode/d3d11va_decoder.h"
#include "decode/d3d11_context.h"
#include "demux/demux.h"
#include "native_log.h"

#include <windows.h>
#include <psapi.h>
#include <dxgi1_3.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

using namespace wdy;

static long long priv_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)))
        return (long long)pmc.PrivateUsage / (1024 * 1024);
    return 0;
}
static void trim(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    if (ctx) ctx->Flush();
    if (!dev) return;
    IDXGIDevice* dg = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dg))) && dg) {
        IDXGIDevice3* dg3 = nullptr;
        if (SUCCEEDED(dg->QueryInterface(IID_PPV_ARGS(&dg3))) && dg3) { dg3->Trim(); dg3->Release(); }
        dg->Release();
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: decoder_pool_probe <file>\n"); return 2; }
    std::printf("start priv=%lldMB\n", priv_mb());
    auto ctx = D3d11Context::create();
    std::printf("device priv=%lldMB\n", priv_mb());
    auto demuxer = Demuxer::open(argv[1]);
    const StreamInfo* v = demuxer.info().video();
    if (!v) { std::printf("no video stream\n"); return 1; }
    AVStream* vstream = nullptr;
    for (unsigned i = 0; i < demuxer.context()->nb_streams; ++i) {
        AVStream* s = demuxer.context()->streams[i];
        if (s && s->index == v->index) vstream = s;
    }
    {
        auto dec = D3d11vaDecoder::create(vstream, ctx->clone());
        const Ffmpeg& ff = Ffmpeg::ensure_loaded();
        const FfmpegApi& api = ff.api();
        AVPacket* pkt = api.av_packet_alloc();
        int frames = 0;
        while (frames == 0) {
            PacketRead r = demuxer.read_packet(pkt);
            if (r == PacketRead::Eof) break;
            if (r == PacketRead::Again) { Sleep(1); continue; }
            if (pkt->stream_index != v->index) { api.av_packet_unref(pkt); continue; }
            try { dec.send_packet(pkt); } catch (const std::exception& e) { std::printf("send: %s\n", e.what()); }
            api.av_packet_unref(pkt);
            try {
                DecodedFrame f = dec.receive_frame();
                auto t = f.d3d11_texture();
                std::printf("got frame tex=%p slice=%zu %dx%d priv=%lldMB\n", t.ptr, t.slice, f.width(), f.height(), priv_mb());
                frames++;
            } catch (const D3d11vaDecoder::FrameUnavailable&) {}
        }
        api.av_packet_free(&pkt);
        std::printf("before decoder release priv=%lldMB\n", priv_mb());
    }
    std::printf("after decoder release priv=%lldMB\n", priv_mb());
    trim(ctx->device(), ctx->context());
    std::printf("after trim priv=%lldMB\n", priv_mb());
    Sleep(200);
    std::printf("after 200ms priv=%lldMB\n", priv_mb());
    ctx.reset();
    std::printf("after device release priv=%lldMB\n", priv_mb());
    return 0;
}
